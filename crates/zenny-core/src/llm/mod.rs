//! LLM client, ported from `src/core/llm_service.cpp`.
//!
//! Ported: the OpenAI-compatible chat-completions request for [`LlmClient::chat`]
//! and [`LlmClient::polish_text`], prompt substitution, context trimming,
//! response cleanup (reasoning prefix, whitespace, wrapping quotes) and usage
//! parsing.
//!
//! Not yet ported: the assistant tool loop itself (`get_app_state`,
//! `search_history`, `update_config` execution), incremental streaming and the
//! token statistics file. The tool schemas live in [`tools`].

pub mod tools;

use std::collections::HashSet;
use std::sync::OnceLock;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use serde_json::{Value, json};

/// Provider settings for one request.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct LlmConfig {
    pub endpoint: String,
    pub model: String,
    pub api_key: String,
    pub system_prompt: String,
    pub user_prompt: String,
    pub managed_local_service: bool,
}

/// Token usage reported by the provider.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct LlmUsage {
    pub prompt_tokens: f64,
    pub cache_hit_tokens: f64,
    pub cache_miss_tokens: f64,
    pub completion_tokens: f64,
    pub total_tokens: f64,
}

impl LlmUsage {
    /// Adds another response's usage to this one.
    pub fn merge(&mut self, other: &LlmUsage) {
        self.prompt_tokens += other.prompt_tokens;
        self.cache_hit_tokens += other.cache_hit_tokens;
        self.cache_miss_tokens += other.cache_miss_tokens;
        self.completion_tokens += other.completion_tokens;
        self.total_tokens += other.total_tokens;
    }
}

/// Reads the provider `usage` block, mirroring the C++ accounting: a missing
/// prompt count falls back to the cache hit/miss split and a missing total to
/// prompt plus completion.
pub fn usage_from_document(document: &Value) -> Option<LlmUsage> {
    let usage = document.get("usage")?;
    if !usage.is_object() {
        return None;
    }
    let number = |key: &str| usage.get(key).and_then(Value::as_f64).unwrap_or(0.0);
    let cache_hit = number("prompt_cache_hit_tokens");
    let cache_miss = number("prompt_cache_miss_tokens");
    let mut prompt = number("prompt_tokens");
    if prompt == 0.0 && (cache_hit > 0.0 || cache_miss > 0.0) {
        prompt = cache_hit + cache_miss;
    }
    let completion = number("completion_tokens");
    let mut total = number("total_tokens");
    if total == 0.0 {
        total = prompt + completion;
    }
    Some(LlmUsage {
        prompt_tokens: prompt,
        cache_hit_tokens: cache_hit,
        cache_miss_tokens: cache_miss,
        completion_tokens: completion,
        total_tokens: total,
    })
}

/// Text plus optional usage returned by a completion.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct LlmOutput {
    pub text: String,
    pub usage: Option<LlmUsage>,
}

/// One message of a chat conversation.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ChatMessage {
    pub role: String,
    pub content: String,
}

/// Result of [`LlmClient::chat`].
#[derive(Debug, Clone, Default, PartialEq)]
pub struct ChatResult {
    pub text: String,
    pub config_updated: bool,
    /// Aggregated usage of every provider response in this turn.
    pub usage: Option<LlmUsage>,
}

/// HTTP client for OpenAI-compatible providers.
#[derive(Clone)]
pub struct LlmClient {
    http: reqwest::Client,
}

impl Default for LlmClient {
    fn default() -> Self {
        Self::new()
    }
}

impl LlmClient {
    pub fn new() -> Self {
        Self {
            http: reqwest::Client::new(),
        }
    }

    /// Uses an existing client, e.g. one configured without a proxy in tests.
    pub fn with_client(http: reqwest::Client) -> Self {
        Self { http }
    }

    /// Sends a short conversation and returns the assistant reply.
    ///
    /// Without the tool loop the assistant can only answer, not change Zenny's
    /// configuration, so `config_updated` is always false for now.
    pub async fn chat(
        &self,
        config: &LlmConfig,
        messages: &[ChatMessage],
    ) -> Result<ChatResult, String> {
        let mut payload = json!({
            "model": config.model,
            "stream": false,
            "messages": prepare_chat(config, messages)?,
        });
        if config.managed_local_service {
            payload["chat_template_kwargs"] = json!({"enable_thinking": false});
        }
        let (status, body) = self
            .post_json(&config.endpoint, &config.api_key, &payload)
            .await?;
        if !(200..300).contains(&status) {
            return Err(format!("LLM request failed (HTTP {status}): "));
        }
        let document: Value =
            serde_json::from_str(&body).map_err(|error| format!("LLM response error: {error}"))?;
        let mut text = message_content(&document)?;
        strip_reasoning_prefix(&mut text);
        Ok(ChatResult {
            text: text.trim().to_owned(),
            config_updated: false,
            usage: usage_from_document(&document),
        })
    }

    /// Streams a chat completion, calling `on_delta` for every content delta
    /// and returning the concatenated reply.
    pub async fn chat_stream(
        &self,
        config: &LlmConfig,
        messages: &[ChatMessage],
        mut on_delta: impl FnMut(&str),
    ) -> Result<ChatResult, String> {
        let mut payload = json!({
            "model": config.model,
            "stream": true,
            "stream_options": {"include_usage": true},
            "messages": prepare_chat(config, messages)?,
        });
        if config.managed_local_service {
            payload["chat_template_kwargs"] = json!({"enable_thinking": false});
        }
        let mut response = self
            .post_stream(&config.endpoint, &config.api_key, &payload)
            .await?;
        let mut buffer = String::new();
        let mut text = String::new();
        let mut usage: Option<LlmUsage> = None;
        'outer: while let Some(chunk) = response
            .chunk()
            .await
            .map_err(|error| format!("LLM request failed: {error}"))?
        {
            buffer.push_str(&String::from_utf8_lossy(&chunk));
            while let Some(newline) = buffer.find('\n') {
                let line: String = buffer.drain(..=newline).collect();
                let Some(data) = line.trim().strip_prefix("data:") else {
                    continue;
                };
                let data = data.trim();
                if data == "[DONE]" {
                    break 'outer;
                }
                let Ok(value) = serde_json::from_str::<Value>(data) else {
                    continue;
                };
                if let Some(current) = usage_from_document(&value) {
                    usage.get_or_insert_with(LlmUsage::default).merge(&current);
                }
                if let Some(delta) = value
                    .pointer("/choices/0/delta/content")
                    .and_then(Value::as_str)
                {
                    text.push_str(delta);
                    on_delta(delta);
                }
            }
        }
        strip_reasoning_prefix(&mut text);
        Ok(ChatResult {
            text: text.trim().to_owned(),
            config_updated: false,
            usage,
        })
    }

    /// Runs an assistant turn with tools: sends the schemas, executes every
    /// requested tool and feeds the results back until the model answers.
    ///
    /// At most eight model round trips are made. `execute` receives the tool
    /// name and arguments and returns the JSON result handed back to the model.
    pub async fn chat_with_tools(
        &self,
        config: &LlmConfig,
        messages: &[ChatMessage],
        mut execute: impl FnMut(&str, &Value) -> Value,
    ) -> Result<ChatResult, String> {
        if config.endpoint.is_empty() || config.model.is_empty() {
            return Err("LLM endpoint or model is not configured".to_owned());
        }
        if messages.is_empty() || messages.len() > 100 {
            return Err("chat requires 1 to 100 messages".to_owned());
        }
        let mut wire: Vec<Value> = Vec::with_capacity(messages.len() + 1);
        wire.push(json!({
            "role": "system",
            "content": if config.system_prompt.is_empty() {
                DEFAULT_ASSISTANT_PROMPT
            } else {
                &config.system_prompt
            },
        }));
        for message in messages {
            wire.push(json!({"role": message.role, "content": message.content}));
        }
        let mut config_updated = false;
        let mut usage: Option<LlmUsage> = None;
        for _ in 0..8 {
            let mut payload = json!({
                "model": config.model,
                "stream": false,
                "messages": wire,
                "tools": tools::chat_tools(),
            });
            if config.managed_local_service {
                payload["chat_template_kwargs"] = json!({"enable_thinking": false});
            }
            let (status, body) = self
                .post_json(&config.endpoint, &config.api_key, &payload)
                .await?;
            if !(200..300).contains(&status) {
                return Err(format!("LLM request failed (HTTP {status}): "));
            }
            let document: Value = serde_json::from_str(&body)
                .map_err(|error| format!("LLM response error: {error}"))?;
            if let Some(current) = usage_from_document(&document) {
                usage.get_or_insert_with(LlmUsage::default).merge(&current);
            }
            let message = document
                .pointer("/choices/0/message")
                .unwrap_or(&Value::Null);
            let content = message
                .get("content")
                .and_then(Value::as_str)
                .unwrap_or_default()
                .to_owned();
            let calls = tools::parse_tool_calls(message)?;
            if calls.is_empty() {
                let mut text = content;
                strip_reasoning_prefix(&mut text);
                return Ok(ChatResult {
                    text: text.trim().to_owned(),
                    config_updated,
                    usage,
                });
            }
            wire.push(json!({
                "role": "assistant",
                "content": content,
                "tool_calls": message.get("tool_calls").cloned().unwrap_or_else(|| json!([])),
            }));
            for call in calls {
                let result = execute(&call.name, &call.arguments);
                if call.name == "update_config" && result.get("ok") == Some(&Value::Bool(true)) {
                    config_updated = true;
                }
                wire.push(json!({
                    "role": "tool",
                    "tool_call_id": call.id,
                    "content": result.to_string(),
                }));
            }
        }
        Err("assistant tool loop did not converge".to_owned())
    }

    /// Corrects `text` with the configured system/user prompts.
    pub async fn polish_text(
        &self,
        config: &LlmConfig,
        text: &str,
        context: &str,
        hotwords: &str,
    ) -> Result<LlmOutput, String> {
        if text.is_empty() {
            return Err("text is empty".to_owned());
        }
        if config.endpoint.is_empty() || config.model.is_empty() {
            return Err("LLM endpoint or model is not configured".to_owned());
        }
        let context = trim_context(context);
        let prompt = |template: &str| substitute(template, text, &context, hotwords);
        let mut payload = json!({
            "model": config.model,
            "stream": false,
            "temperature": 0.1,
            "reasoning_effort": "low",
            "messages": [
                {"role": "system", "content": prompt(&config.system_prompt)},
                {"role": "user", "content": prompt(&config.user_prompt)},
            ],
        });
        if config.managed_local_service {
            payload["chat_template_kwargs"] = json!({"enable_thinking": false});
        }
        let (status, body) = self
            .post_json(&config.endpoint, &config.api_key, &payload)
            .await?;
        if !(200..300).contains(&status) {
            return Err(format!("LLM request failed (HTTP {status}): "));
        }
        let document: Value =
            serde_json::from_str(&body).map_err(|error| format!("LLM response error: {error}"))?;
        let mut result = message_content(&document)?;
        strip_reasoning_prefix(&mut result);
        result = result.trim().to_owned();
        if result.len() >= 2 && result.starts_with('"') && result.ends_with('"') {
            result = result[1..result.len() - 1].trim().to_owned();
        }
        let usage = usage_from_document(&document);
        Ok(LlmOutput {
            text: result,
            usage,
        })
    }

    async fn post_json(
        &self,
        endpoint: &str,
        api_key: &str,
        payload: &Value,
    ) -> Result<(u16, String), String> {
        let mut request = self
            .http
            .post(endpoint)
            .header("Content-Type", "application/json")
            .timeout(Duration::from_secs(60));
        for (name, value) in provider_headers(endpoint) {
            request = request.header(name, value);
        }
        if !api_key.is_empty() {
            request = request.bearer_auth(api_key);
        }
        let response = request
            .json(payload)
            .send()
            .await
            .map_err(|error| format!("LLM request failed (HTTP 0): {error}"))?;
        let status = response.status().as_u16();
        let body = response
            .text()
            .await
            .map_err(|error| format!("LLM request failed (HTTP {status}): {error}"))?;
        Ok((status, body))
    }
    async fn post_stream(
        &self,
        endpoint: &str,
        api_key: &str,
        payload: &Value,
    ) -> Result<reqwest::Response, String> {
        let mut request = self
            .http
            .post(endpoint)
            .header("Content-Type", "application/json")
            .timeout(Duration::from_secs(60));
        for (name, value) in provider_headers(endpoint) {
            request = request.header(name, value);
        }
        if !api_key.is_empty() {
            request = request.bearer_auth(api_key);
        }
        let response = request
            .json(payload)
            .send()
            .await
            .map_err(|error| format!("LLM request failed (HTTP 0): {error}"))?;
        let status = response.status();
        if !status.is_success() {
            return Err(format!("LLM request failed (HTTP {}): ", status.as_u16()));
        }
        Ok(response)
    }
}

/// Validates the conversation and builds the OpenAI message list, shared by
/// the blocking and streaming chat calls.
fn prepare_chat(config: &LlmConfig, messages: &[ChatMessage]) -> Result<Vec<Value>, String> {
    if config.endpoint.is_empty() || config.model.is_empty() {
        return Err("LLM endpoint or model is not configured".to_owned());
    }
    if messages.is_empty() || messages.len() > 100 {
        return Err("chat requires 1 to 100 messages".to_owned());
    }
    let mut history = Vec::new();
    let mut total = 0usize;
    for (index, message) in messages.iter().enumerate() {
        if (message.role != "user" && message.role != "assistant")
            || message.content.is_empty()
            || message.content.len() > 32_000
        {
            return Err("invalid chat message".to_owned());
        }
        total += message.content.len();
        if total > 200_000 {
            return Err("invalid chat message".to_owned());
        }
        if message.role == "user" && message.content.chars().count() > 100 {
            return Err("user message must not exceed 100 characters".to_owned());
        }
        if index + 1 != messages.len() {
            history.push(json!({"role": message.role, "content": message.content}));
        }
    }
    let last = messages.last().expect("checked non-empty");
    if last.role != "user" {
        return Err("last chat message must be from the user".to_owned());
    }
    let system_prompt = if config.system_prompt.is_empty() {
        DEFAULT_ASSISTANT_PROMPT
    } else {
        &config.system_prompt
    };
    let mut chat_messages = vec![json!({"role": "system", "content": system_prompt})];
    chat_messages.extend(history);
    chat_messages.push(json!({"role": "user", "content": last.content}));
    Ok(chat_messages)
}

const DEFAULT_ASSISTANT_PROMPT: &str = "You are Zenny's built-in assistant. Help the user with Zenny's settings, \
     usage, local APIs and voice recognition history, and answer in the user's \
     language. Tool access is not available yet, so explain how to change a \
     setting instead of claiming you changed it.";

/// Extracts `choices[0].message.content`, the shape every OpenAI-compatible
/// provider returns.
fn message_content(document: &Value) -> Result<String, String> {
    document
        .pointer("/choices/0/message/content")
        .and_then(Value::as_str)
        .map(str::to_owned)
        .ok_or_else(|| "LLM response error: missing choices[0].message.content".to_owned())
}

/// Drops a leading reasoning block such as `...</think>`.
fn strip_reasoning_prefix(text: &mut String) {
    if let Some(position) = text.find("</think>") {
        text.drain(..position + 8);
    }
}

fn substitute(template: &str, text: &str, context: &str, hotwords: &str) -> String {
    template
        .replace("{{input}}", text)
        .replace("{{context}}", context)
        .replace("{{hotwords}}", hotwords)
}

/// Keeps the context short and deduplicated so unrelated screen content is not
/// mistaken for text to process, without dropping misheard terms (fixing those
/// is the point of the context).
fn trim_context(context: &str) -> String {
    const MAX_LINES: usize = 24;
    const MAX_TOKENS: usize = 160;
    const MAX_BYTES: usize = 1600;
    const MAX_LINE_BYTES: usize = 80;

    let mut result = String::new();
    let mut seen = HashSet::new();
    let mut append = |piece: &str| -> bool {
        if piece.is_empty() || piece.len() > MAX_LINE_BYTES {
            return true;
        }
        if !seen.insert(piece.to_owned()) {
            return true;
        }
        if result.len() + piece.len() + 1 > MAX_BYTES {
            return false;
        }
        if !result.is_empty() {
            result.push(' ');
        }
        result.push_str(piece);
        true
    };

    if !context.contains('\n') {
        // A space separated term list from the UIA/OCR extractor.
        let mut tokens = 0;
        for token in context.split(' ') {
            if tokens >= MAX_TOKENS {
                break;
            }
            let trimmed = token.trim();
            if trimmed.is_empty() {
                continue;
            }
            if !append(trimmed) {
                break;
            }
            tokens += 1;
        }
        return result;
    }

    for (lines, line) in context.split('\n').enumerate() {
        if lines >= MAX_LINES {
            break;
        }
        let trimmed = line.trim();
        if trimmed.is_empty() || !append(trimmed) {
            break;
        }
    }
    result
}

/// What providers ask of clients beyond the protocol: a name of our own, and
/// for OpenCode a stable session id with every request.
fn provider_headers(endpoint: &str) -> Vec<(&'static str, String)> {
    let mut headers = vec![(
        "User-Agent",
        concat!("Zenny/", env!("CARGO_PKG_VERSION")).to_owned(),
    )];
    if endpoint.contains("opencode.ai") {
        headers.push(("x-opencode-session", client_session_id().to_owned()));
    }
    headers
}

/// One per process: OpenCode routes a conversation and its prompt cache by it.
fn client_session_id() -> &'static str {
    static ID: OnceLock<String> = OnceLock::new();
    ID.get_or_init(|| {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let mixed = (nanos as u64) ^ ((nanos >> 64) as u64);
        format!("ses_{mixed:016x}{:016x}", std::process::id())
    })
}

#[cfg(test)]
mod tests {
    use super::{substitute, trim_context};

    #[test]
    fn trims_and_deduplicates_a_term_list() {
        let context = "alpha beta alpha gamma";
        assert_eq!(trim_context(context), "alpha beta gamma");
    }

    #[test]
    fn trims_lines_and_drops_duplicates() {
        let context = "first line\nsecond line\nsecond line\nthird";
        assert_eq!(trim_context(context), "first line second line third");
    }

    #[test]
    fn caps_the_context_size() {
        let context = (0..100)
            .map(|index| format!("term{index:03}"))
            .collect::<Vec<_>>()
            .join(" ");
        let trimmed = trim_context(&context);
        assert!(trimmed.len() <= 1600);
        assert!(trimmed.starts_with("term000"));
    }

    #[test]
    fn substitutes_every_placeholder() {
        assert_eq!(
            substitute("{{input}} | {{context}} | {{hotwords}}", "a", "b", "c"),
            "a | b | c"
        );
    }

    #[tokio::test]
    async fn streams_chat_deltas_from_sse() {
        use axum::Router;
        use axum::routing::post;

        let app = Router::new().route(
            "/v1/chat/completions",
            post(|| async {
                (
                    [("content-type", "text/event-stream")],
                    "data: {\"choices\":[{\"delta\":{\"content\":\"hel\"}}]}\n\n\
                     data: {\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}\n\n\
                     data: {\"choices\":[],\"usage\":{\"prompt_tokens\":7,\"completion_tokens\":3,\"total_tokens\":10,\"prompt_cache_hit_tokens\":2}}\n\n\
                     data: [DONE]\n\n",
                )
            }),
        );
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        tokio::spawn(async move {
            axum::serve(listener, app).await.unwrap();
        });
        let config = super::LlmConfig {
            endpoint: format!("http://{address}/v1/chat/completions"),
            model: "test".to_owned(),
            ..Default::default()
        };
        let messages = [super::ChatMessage {
            role: "user".to_owned(),
            content: "hi".to_owned(),
        }];
        let mut deltas = Vec::new();
        let result = super::LlmClient::new()
            .chat_stream(&config, &messages, |delta| deltas.push(delta.to_owned()))
            .await
            .unwrap();
        assert_eq!(deltas, ["hel", "lo"]);
        assert_eq!(result.text, "hello");
        let usage = result.usage.unwrap();
        assert_eq!(usage.prompt_tokens, 7.0);
        assert_eq!(usage.completion_tokens, 3.0);
        assert_eq!(usage.total_tokens, 10.0);
        assert_eq!(usage.cache_hit_tokens, 2.0);
    }

    #[tokio::test]
    async fn executes_tool_calls_until_the_model_answers() {
        use std::sync::Arc;
        use std::sync::atomic::{AtomicUsize, Ordering};

        use axum::Json;
        use axum::Router;
        use axum::routing::post;

        let turns = Arc::new(AtomicUsize::new(0));
        let counter = Arc::clone(&turns);
        let app = Router::new().route(
            "/v1/chat/completions",
            post(move || {
                let counter = Arc::clone(&counter);
                async move {
                    let turn = counter.fetch_add(1, Ordering::SeqCst);
                    if turn == 0 {
                        Json(serde_json::json!({"choices": [{"message": {
                            "role": "assistant",
                            "content": null,
                            "tool_calls": [{
                                "id": "call_1",
                                "type": "function",
                                "function": {"name": "update_config", "arguments": "{\"theme\":\"dark\"}"}
                            }]
                        }}]}))
                    } else {
                        Json(serde_json::json!({"choices": [{"message": {
                            "role": "assistant",
                            "content": "done"
                        }}]}))
                    }
                }
            }),
        );
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        tokio::spawn(async move {
            axum::serve(listener, app).await.unwrap();
        });
        let config = super::LlmConfig {
            endpoint: format!("http://{address}/v1/chat/completions"),
            model: "test".to_owned(),
            ..Default::default()
        };
        let messages = [super::ChatMessage {
            role: "user".to_owned(),
            content: "make it dark".to_owned(),
        }];
        let mut executed = Vec::new();
        let result = super::LlmClient::new()
            .chat_with_tools(&config, &messages, |name, arguments| {
                executed.push((name.to_owned(), arguments.clone()));
                serde_json::json!({"ok": true})
            })
            .await
            .unwrap();
        assert_eq!(result.text, "done");
        assert!(result.config_updated);
        assert_eq!(executed.len(), 1);
        assert_eq!(executed[0].0, "update_config");
        assert_eq!(executed[0].1["theme"], "dark");
        assert_eq!(turns.load(Ordering::SeqCst), 2);
    }
}
