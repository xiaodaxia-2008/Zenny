#pragma once
#include <string>
#include <string_view>

namespace zenny::core
{
inline constexpr std::string_view webUiHead = R"ZENNY(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Zenny — 语音服务与 AI 对话</title>
<link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/@awesome.me/webawesome@3.16.0/dist-cdn/styles/webawesome.css">
<script type="module" src="https://cdn.jsdelivr.net/npm/@awesome.me/webawesome@3.16.0/dist-cdn/webawesome.loader.js"></script>
<script>
(() => {
  const m = window.matchMedia?.('(prefers-color-scheme: dark)');
  const sync = () => document.documentElement.classList.toggle('wa-dark', !!m?.matches);
  sync();
  m?.addEventListener?.('change', sync);
})();
</script>
<style>
:root{
  --bg:var(--wa-color-surface-lowered,#f4f6fb);
  --surface:var(--wa-color-surface-default,#ffffff);
  --surface-2:var(--wa-color-neutral-fill-quiet,#eef2f8);
  --border:var(--wa-color-neutral-border-normal,#dde3ee);
  --text:var(--wa-color-text-normal,#172236);
  --muted:var(--wa-color-text-quiet,#5b6b84);
  --accent:var(--wa-color-brand-fill-loud,#2563eb);
  --accent-hover:var(--wa-color-brand-fill-loud,#1d4ed8);
  --accent-soft:var(--wa-color-brand-fill-quiet,#e8f0fe);
  --danger:var(--wa-color-danger-fill-loud,#dc2626);
  --ok:var(--wa-color-success-text,#15803d);
  --shadow:var(--wa-shadow-m,0 6px 24px rgba(18,32,58,.07));
  --radius:var(--wa-border-radius-l,14px);
  --radius-sm:var(--wa-border-radius-m,9px);
  font:15px/1.55 var(--wa-font-sans,system-ui,-apple-system,"Segoe UI",Roboto,sans-serif);
  color:var(--text);background:var(--bg);
}
@media(prefers-color-scheme:dark){
  :root{
    --bg:var(--wa-color-surface-lowered,#0f172a);
    --surface:var(--wa-color-surface-default,#182235);
    --surface-2:var(--wa-color-neutral-fill-quiet,#212e45);
    --border:var(--wa-color-neutral-border-normal,#2b3a55);
    --text:var(--wa-color-text-normal,#e6edf7);
    --muted:var(--wa-color-text-quiet,#9aa9c1);
    --accent:var(--wa-color-brand-fill-loud,#3b82f6);
    --accent-hover:var(--wa-color-brand-fill-loud,#60a5fa);
    --accent-soft:var(--wa-color-brand-fill-quiet,#1e3a5f);
    --danger:var(--wa-color-danger-fill-loud,#f87171);
    --ok:var(--wa-color-success-text,#4ade80);
    --shadow:var(--wa-shadow-l,0 8px 28px rgba(0,0,0,.35));
  }
}
*{box-sizing:border-box}
body{margin:0;min-height:100vh;display:flex;flex-direction:column;background:var(--bg);color:var(--text)}
header{
  background:var(--surface);border-bottom:1px solid var(--border);
  padding:.85rem 1.5rem;display:flex;flex-wrap:wrap;gap:.8rem;
  align-items:center;justify-content:space-between;position:sticky;top:0;z-index:10;
  backdrop-filter:blur(8px);
}
.brand{display:flex;align-items:center;gap:.65rem}
.brand-icon{
  width:2rem;height:2rem;border-radius:10px;background:var(--accent-soft);color:var(--accent);
  display:inline-flex;align-items:center;justify-content:center;font-size:1rem;flex:none;
}
.brand h1{margin:0;font-size:1.18rem;font-weight:700;letter-spacing:-.01em}
zenny-recorder{display:flex;flex-wrap:wrap;align-items:center;gap:.55rem}
.rec-pill{
  display:inline-flex;align-items:center;gap:.45rem;padding:.34rem .78rem;
  border-radius:999px;background:var(--surface-2);border:1px solid var(--border);
  font-size:.86rem;color:var(--muted);max-width:340px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;
}
.rec-dot{width:8px;height:8px;border-radius:50%;background:var(--muted);flex:none}
.rec-pill.active .rec-dot{background:var(--danger);box-shadow:0 0 0 4px rgba(220,38,38,.2)}
.rec-pill.active{color:var(--danger);border-color:rgba(220,38,38,.35)}
main{
  width:100%;max-width:1060px;margin:1.25rem auto;padding:0 1rem;
  display:flex;flex-direction:column;gap:1rem;flex:1;
}
wa-card.panel-card{width:100%;--spacing:1.15rem}
.card{
  background:var(--surface);border:1px solid var(--border);border-radius:var(--radius);
  padding:1.15rem 1.25rem;box-shadow:var(--shadow);
}
.card-head{display:flex;align-items:center;justify-content:space-between;margin-bottom:.9rem;gap:.5rem}
.card-head h2{margin:0;font-size:1.05rem;font-weight:650;display:inline-flex;align-items:center;gap:.45rem}
#messages{
  height:54vh;min-height:280px;overflow:auto;background:var(--bg);
  border:1px solid var(--border);border-radius:var(--radius-sm);
  padding:.85rem;display:flex;flex-direction:column;gap:.65rem;
}
.empty-hint{margin:auto;color:var(--muted);font-size:.9rem;text-align:center}
.msg{
  max-width:88%;padding:.68rem .95rem;border-radius:12px;
  white-space:pre-wrap;word-break:break-word;line-height:1.5;
  background:var(--surface);border:1px solid var(--border);align-self:flex-start;
}
.msg.user{background:var(--accent-soft);border-color:transparent;align-self:flex-end}
.composer{margin-top:.85rem;display:flex;flex-direction:column;gap:.55rem}
.composer-actions{display:flex;align-items:center;justify-content:space-between;gap:.5rem;flex-wrap:wrap}
.btn-group{display:flex;gap:.5rem;align-items:center;flex-wrap:wrap}
textarea,input,select{
  width:100%;padding:.52rem .72rem;border:1px solid var(--border);border-radius:var(--radius-sm);
  background:var(--bg);color:var(--text);font:inherit;transition:border-color .15s,box-shadow .15s;
}
textarea:focus,input:focus,select:focus{outline:none;border-color:var(--accent);box-shadow:0 0 0 3px rgba(37,99,235,.15)}
textarea{resize:vertical}
label{display:block;margin:.68rem 0;font-size:.9rem;color:var(--muted)}
label > span.lbl{display:block;margin-bottom:.28rem;color:var(--text);font-weight:500;font-size:.88rem}
label.check{display:flex;align-items:center;gap:.5rem;margin:.48rem 0;color:var(--text);cursor:pointer}
label.check input[type=checkbox]{width:auto;accent-color:var(--accent)}
button{
  background:var(--accent);color:#fff;border:0;border-radius:var(--radius-sm);
  padding:.5rem .95rem;font:inherit;font-size:.9rem;font-weight:500;
  cursor:pointer;display:inline-flex;align-items:center;gap:.4rem;
  transition:filter .15s,background .15s,opacity .15s;
}
button:hover:not(:disabled){filter:brightness(1.06)}
button.secondary{background:var(--surface-2);color:var(--text);border:1px solid var(--border)}
button.secondary:hover:not(:disabled){background:var(--border);filter:none}
button.danger{background:var(--danger)}
button:disabled{opacity:.48;cursor:not-allowed}
.tabs{display:flex;gap:.5rem;align-items:center;flex-wrap:wrap}
.tab-btn{
  background:var(--surface);color:var(--muted);border:1px solid var(--border);
  padding:.48rem 1rem;border-radius:10px;display:inline-flex;align-items:center;gap:.45rem;
}
.tab-btn.active{background:var(--accent);color:#fff;border-color:var(--accent)}
.tab-badge{width:8px;height:8px;border-radius:50%;background:#22c55e;display:none}
.tab-btn.updated .tab-badge{display:inline-block}
.tab-panel[hidden]{display:none}
.section-box{border-top:1px solid var(--border);margin-top:1rem;padding-top:.9rem}
.section-box summary{cursor:pointer;font-weight:650;font-size:1rem;list-style:none;display:flex;align-items:center;justify-content:space-between;margin-bottom:.6rem}
.section-box summary::-webkit-details-marker{display:none}
.grid-2{display:grid;grid-template-columns:1fr 1fr;gap:.65rem}
.status{min-height:1.35rem;font-size:.86rem;color:var(--muted);margin:.45rem 0 0}
.status.ok{color:var(--ok)}
.status.err{color:var(--danger)}
.history-toolbar{display:flex;gap:.5rem;align-items:center;flex-wrap:wrap;margin-bottom:.85rem}
.history-toolbar input{flex:1;min-width:180px}
.history-list{display:flex;flex-direction:column;gap:.65rem;max-height:58vh;overflow:auto}
.history-item{border:1px solid var(--border);border-radius:var(--radius-sm);padding:.75rem .9rem;background:var(--bg);display:flex;flex-direction:column;gap:.45rem}
.history-meta{display:flex;align-items:center;justify-content:space-between;gap:.5rem;font-size:.82rem;color:var(--muted)}
.history-text{white-space:pre-wrap;word-break:break-word;line-height:1.5}
.history-actions{display:flex;gap:.4rem;align-items:center;flex-wrap:wrap}
.history-actions button{padding:.32rem .65rem;font-size:.82rem}
.history-pager{display:flex;align-items:center;justify-content:space-between;gap:.5rem;margin-top:.85rem;flex-wrap:wrap}
progress{width:100%;height:7px;border-radius:999px;overflow:hidden;margin-top:.4rem}
progress[hidden]{display:none}
@media(max-width:860px){
  #messages{height:40vh}
  .grid-2{grid-template-columns:1fr}
}
</style>
</head>
<body>
<header>
  <div class="brand">
    <span class="brand-icon" aria-hidden="true"><wa-icon name="microphone-lines"></wa-icon></span>
    <h1>Zenny</h1>
    <wa-badge variant="brand" appearance="filled-outlined">语音服务与 AI 控制台</wa-badge>
  </div>
  <zenny-recorder></zenny-recorder>
</header>

<main>
  <div class="tabs" role="tablist">
    <button type="button" role="tab" aria-selected="true" class="tab-btn active" data-tab="chat-tab">
      <wa-icon name="comments"></wa-icon>AI 对话
    </button>
    <button type="button" role="tab" aria-selected="false" class="tab-btn" data-tab="history-tab">
      <wa-icon name="clock-rotate-left"></wa-icon>识别历史
    </button>
    <button type="button" role="tab" aria-selected="false" class="tab-btn" data-tab="config-tab">
      <wa-icon name="sliders"></wa-icon>配置状态<span class="tab-badge" aria-hidden="true"></span>
    </button>
  </div>
  <section id="chat-tab" class="tab-panel">
    <wa-card class="panel-card"><zenny-chat style="display:block"></zenny-chat></wa-card>
  </section>
  <section id="history-tab" class="tab-panel" hidden>
    <wa-card class="panel-card">
      <div class="card-head">
        <h2><wa-icon name="clock-rotate-left"></wa-icon>识别历史</h2>
      </div>
      <zenny-history></zenny-history>
    </wa-card>
  </section>
  <section id="config-tab" class="tab-panel" hidden>
    <wa-card class="panel-card">
      <div class="card-head">
        <h2><wa-icon name="sliders"></wa-icon>当前配置状态</h2>
      </div>
      <zenny-settings></zenny-settings>
      <wa-divider></wa-divider>
      <details class="section-box" style="border-top:0;margin-top:0;padding-top:.2rem" open>
        <summary>当前 LLM 配置</summary>
        <zenny-provider></zenny-provider>
      </details>
    </wa-card>
  </section>
</main>

)ZENNY";
inline constexpr std::string_view webUiScript = R"ZENNY(<script>
'use strict';
const el = id => document.getElementById(id);
const api = async (path, body) => {
  const r = await fetch(path, body === undefined ? {} : {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body)
  });
  const j = await r.json();
  if (!r.ok || j.success === false) {
    throw new Error(j.message || j.error?.message || '请求失败');
  }
  return j;
};
const setStatus = (node, text, kind = '') => {
  node.textContent = text;
  node.className = 'status' + (kind ? ' ' + kind : '');
};

class ZennyChat extends HTMLElement {
  connectedCallback() {
    this.history = [];
    this.innerHTML = `
      <div class="card-head">
        <h2><wa-icon name="comments"></wa-icon>AI 对话</h2>
        <button id="clear" type="button" class="secondary">清空对话</button>
      </div>
      <div id="messages" aria-live="polite"><div class="empty-hint">发送一条消息开始对话，或使用录音识别自动填入</div></div>
      <div class="composer">
        <textarea id="prompt" rows="3" maxlength="100" placeholder="输入消息（最多 100 字），Ctrl+Enter 发送"></textarea>
        <div class="composer-actions">
          <div id="status" class="status" role="status"></div>
          <button id="send" type="button">发送</button>
        </div>
      </div>`;
    el('send').onclick = () => this.send();
    el('prompt').onkeydown = e => { if (e.ctrlKey && e.key === 'Enter') this.send(); };
    el('clear').onclick = () => {
      this.history.length = 0;
      el('messages').innerHTML = '<div class="empty-hint">对话已清空</div>';
    };
  }
  addMessage(role, text) {
    const box = el('messages');
    const hint = box.querySelector('.empty-hint');
    if (hint) hint.remove();
    const node = document.createElement('div');
    node.className = 'msg ' + role;
    node.textContent = (role === 'user' ? '我：' : 'AI：') + text;
    box.append(node);
    node.scrollIntoView({ block: 'nearest' });
  }
  async send() {
    const prompt = el('prompt');
    const text = prompt.value.trim();
    if (!text) return;
    if (Array.from(text).length > 100) {
      setStatus(el('status'), '每次输入不能超过 100 个字', 'err');
      return;
    }
    prompt.value = '';
    this.addMessage('user', text);
    this.history.push({ role: 'user', content: text });
    el('send').disabled = true;
    setStatus(el('status'), '正在生成…');
    try {
      const r = await api('/api/chat', { messages: this.history });
      if (r.configUpdated) {
        await Promise.all([
          document.querySelector('zenny-settings')?.load(),
          document.querySelector('zenny-provider')?.load()
        ]);
        const cfgTab = document.querySelector('[data-tab="config-tab"]');
        if (cfgTab && !cfgTab.classList.contains('active')) {
          cfgTab.classList.add('updated');
        }
      }
      this.history.push({ role: 'assistant', content: r.text });
      this.addMessage('assistant', r.text);
      setStatus(el('status'), '');
    } catch (e) {
      this.history.pop();
      setStatus(el('status'), e.message, 'err');
    } finally {
      el('send').disabled = false;
    }
  }
}

class ZennySettings extends HTMLElement {
  connectedCallback() {
    this.installing = false;
    this.innerHTML = `
      <form id="settings">
        <div class="grid-2">
          <label><span class="lbl">录音快捷键</span><input name="triggerHotkey" placeholder="例如 Ctrl+Alt+Space"></label>
          <label><span class="lbl">模式切换快捷键</span><input name="modeSwitchHotkey" placeholder="例如 Ctrl+Alt+Enter"></label>
        </div>
        <label><span class="lbl">修订选中文字快捷键</span><input name="revisionHotkey" placeholder="例如 Ctrl+Alt+R"></label>
        <div class="grid-2">
          <label><span class="lbl">停止并直接发送快捷键</span><input name="stopAsrHotkey" placeholder="可选"></label>
          <label><span class="lbl">停止并 AI 修正快捷键</span><input name="stopLlmHotkey" placeholder="可选"></label>
        </div>
        <label><span class="lbl">停止并 OCR+AI 修正快捷键</span><input name="stopOcrLlmHotkey" placeholder="可选"></label>
        <label><span class="lbl">识别模型</span><select name="asrProviderId"></select></label>
        <div class="btn-group">
          <button type="button" id="install-model" class="secondary">安装所选模型</button>
          <button type="button" id="cancel-model" class="secondary">取消下载</button>
        </div>
        <progress id="model-progress" max="100" value="0" hidden></progress>
        <p id="model-status" class="status" role="status"></p>
        <div class="grid-2">
          <label><span class="lbl">LLM 提供商</span><select name="llmProviderId"></select></label>
          <label><span class="lbl">处理模式</span>
            <select name="activeMode">
              <option value="asr_only">语音识别</option>
              <option value="asr_llm">识别并润色</option>
              <option value="asr_llm_ocr">识别、截图上下文并润色</option>
            </select>
          </label>
        </div>
        <div class="grid-2">
          <label><span class="lbl">粘贴延迟 (ms)</span><input name="pasteDelayMs" type="number" min="0" max="5000"></label>
          <label><span class="lbl">浮窗透明度</span><input name="overlayOpacity" type="number" min="0.1" max="1" step="0.05"></label>
        </div>
        <label class="check"><input type="checkbox" name="useClipboard">使用剪贴板粘贴</label>
        <label class="check"><input type="checkbox" name="copyToClipboard">保留结果在剪贴板</label>
        <label class="check"><input type="checkbox" name="restoreClipboard">粘贴后恢复剪贴板</label>
        <label><span class="lbl">热词（每行一个）</span><textarea name="hotwords" rows="3"></textarea></label>
        <label><span class="lbl">正则替换规则（每行一条：正则 => 替换文本）</span><textarea name="regexReplacements" rows="3" placeholder="[Cc]\s*加\s*加 => C++"></textarea></label>
        <div class="grid-2">
          <label><span class="lbl">语音合成</span>
            <select name="ttsProvider">
              <option value="edge">Edge TTS</option>
              <option value="melo">Melo TTS</option>
            </select>
          </label>
          <label><span class="lbl">Edge 声音</span><input name="ttsEdgeVoice"></label>
        </div>
        <div class="composer-actions" style="margin-top:.8rem">
          <p id="settings-status" class="status" role="status"></p>
          <button type="submit">保存设置</button>
        </div>
      </form>`;
    const form = el('settings');
    el('install-model').onclick = async () => {
      try {
        await api('/api/models/install', { id: form.elements.asrProviderId.value });
        await this.refreshModelStatus();
      } catch (e) {
        setStatus(el('model-status'), e.message, 'err');
      }
    };
    el('cancel-model').onclick = async () => {
      await api('/api/models/install/cancel', {});
      await this.refreshModelStatus();
    };
    form.onsubmit = async e => {
      e.preventDefault();
      try {
        const data = {};
        for (const field of form.elements) {
          if (!field.name) continue;
          data[field.name] = field.type === 'checkbox'
            ? field.checked
            : field.type === 'number'
              ? Number(field.value)
              : field.name === 'hotwords'
                ? field.value.split('\n').map(x => x.trim()).filter(Boolean)
                : field.name === 'regexReplacements'
                  ? field.value.split('\n').map(x => x.trim()).filter(Boolean).map(line => {
                      const sep = line.indexOf('=>');
                      if (sep < 0) throw new Error('正则替换格式应为：正则 => 替换文本');
                      return { pattern: line.slice(0, sep).trim(), replacement: line.slice(sep + 2).replace(/^\s+/, '') };
                    })
                  : field.value;
        }
        await api('/api/config', data);
        setStatus(el('settings-status'), '设置已保存', 'ok');
        await document.querySelector('zenny-provider')?.load();
      } catch (e) {
        setStatus(el('settings-status'), e.message, 'err');
      }
    };
    this.load();
    this.refreshModelStatus();
    setInterval(() => this.refreshModelStatus(), 1500);
  }
  async load() {
    const form = el('settings');
    try {
      const [options, config] = await Promise.all([api('/api/options'), api('/api/config')]);
      for (const [name, items] of [['asrProviderId', options.asr], ['llmProviderId', options.llm]]) {
        const select = form.elements[name];
        select.replaceChildren();
        for (const item of items) {
          const option = document.createElement('option');
          option.value = item.id;
          option.textContent = item.name + (item.installed === false ? '（未安装）' : '');
          select.append(option);
        }
      }
      const s = config.data;
      for (const field of form.elements) {
        if (!field.name) continue;
        if (field.type === 'checkbox') {
          field.checked = !!s[field.name];
          continue;
        }
        field.value = field.name === 'hotwords'
          ? (s.hotwords || []).join('\n')
          : field.name === 'regexReplacements'
            ? (s.regexReplacements || []).map(r => `${r.pattern} => ${r.replacement}`).join('\n')
            : (field.name === 'activeMode' && s.activeMode === 'asr' ? 'asr_only' : s[field.name] ?? '');
      }
      setStatus(el('settings-status'), '');
    } catch (e) {
      setStatus(el('settings-status'), e.message, 'err');
    }
  }
  async refreshModelStatus() {
    try {
      const s = await api('/api/models/install');
      el('install-model').disabled = s.running;
      el('cancel-model').disabled = !s.running;
      const prog = el('model-progress');
      prog.hidden = !s.running;
      if (s.running) {
        this.installing = true;
        if (s.phase === 'extracting') {
          prog.removeAttribute('value');
          setStatus(el('model-status'), '正在解压…');
        } else if (s.total) {
          const pct = Math.round(s.received * 100 / s.total);
          prog.value = pct;
          setStatus(el('model-status'), '正在下载 ' + pct + '%');
        } else {
          prog.removeAttribute('value');
          setStatus(el('model-status'), '正在下载 ' + Math.round(s.received / 1048576) + ' MB');
        }
      } else if (this.installing) {
        this.installing = false;
        setStatus(el('model-status'), s.error || '模型安装完成', s.error ? 'err' : 'ok');
        if (!s.error) await this.load();
      }
    } catch (e) {
      setStatus(el('model-status'), e.message, 'err');
    }
  }
}
)ZENNY";
inline constexpr std::string_view webUiScriptTail = R"ZENNY(
class ZennyProvider extends HTMLElement {
  connectedCallback() {
    this.innerHTML = `
      <form id="provider">
        <label><span class="lbl">接口地址</span><input name="endpoint" type="url" required placeholder="https://api.deepseek.com/v1/chat/completions"></label>
        <label><span class="lbl">模型</span><input name="model" required placeholder="deepseek-chat"></label>
        <label><span class="lbl">API 密钥（留空保留已有密钥）</span><input name="apiKey" type="password" autocomplete="off"></label>
        <div class="composer-actions" style="margin-top:.8rem">
          <p id="provider-status" class="status" role="status"></p>
          <button type="submit">保存 LLM 配置</button>
        </div>
      </form>`;
    const form = el('provider');
    form.onsubmit = async e => {
      e.preventDefault();
      const payload = {
        endpoint: form.elements.endpoint.value,
        model: form.elements.model.value
      };
      if (form.elements.apiKey.value) payload.apiKey = form.elements.apiKey.value;
      try {
        await api('/api/config/llm', payload);
        await this.load();
        setStatus(el('provider-status'), 'LLM 配置已保存', 'ok');
      } catch (e) {
        setStatus(el('provider-status'), e.message, 'err');
      }
    };
    this.load();
  }
  async load() {
    const form = el('provider');
    try {
      const p = await api('/api/config/llm');
      form.elements.endpoint.value = p.endpoint || '';
      form.elements.model.value = p.model || '';
      form.elements.apiKey.value = '';
      setStatus(el('provider-status'), p.apiKeyConfigured ? '已配置密钥' : '');
    } catch (e) {
      setStatus(el('provider-status'), e.message, 'err');
    }
  }
}

class ZennyRecorder extends HTMLElement {
  connectedCallback() {
    this.innerHTML = `
      <span class="rec-pill" id="rec-pill"><span class="rec-dot"></span><span id="recording">读取中</span></span>
      <button id="record-start" type="button">开始录音</button>
      <button id="record-stop" type="button" class="secondary">结束录音</button>`;
    for (const action of ['start', 'stop']) {
      el('record-' + action).onclick = async () => {
        try {
          const r = await api('/api/recording/' + action, {});
          if (r.text) {
            document.querySelector('zenny-chat')?.addMessage('user', r.text);
            document.querySelector('zenny-history')?.refresh();
          }
          await this.refresh();
        } catch (e) {
          el('recording').textContent = e.message;
        }
      };
    }
    this.refresh();
    setInterval(() => this.refresh(), 3000);
  }
  async refresh() {
    try {
      const r = await api('/api/recording');
      el('rec-pill').classList.toggle('active', !!r.recording);
      el('record-start').disabled = !!r.recording;
      el('record-stop').disabled = !r.recording;
      el('recording').textContent = r.recording
        ? '录音中'
        : (r.hotkey_error ? '快捷键错误：' + r.hotkey_error
          : r.mode_hotkey_error ? '模式快捷键错误：' + r.mode_hotkey_error
          : r.revision_hotkey_error ? '修订快捷键错误：' + r.revision_hotkey_error
          : r.error ? '提示：' + r.error
          : r.text ? '最近识别：' + r.text
          : '就绪');
    } catch (e) {
      el('recording').textContent = e.message;
    }
  }
}

class ZennyHistory extends HTMLElement {
  connectedCallback() {
    this.offset = 0;
    this.limit = 50;
    this.query = '';
    this.innerHTML = `
      <form id="history-search-form" class="history-toolbar">
        <input id="history-query" type="search" placeholder="搜索识别历史关键词...">
        <button type="submit">搜索</button>
        <button id="history-refresh" type="button" class="secondary">刷新</button>
        <button id="history-clear" type="button" class="danger">清空</button>
      </form>
      <div id="history-list" class="history-list"></div>
      <div class="history-pager">
        <div class="btn-group">
          <button id="history-prev" type="button" class="secondary">上一页</button>
          <button id="history-next" type="button" class="secondary">下一页</button>
        </div>
        <div id="history-status" class="status" style="margin:0"></div>
      </div>`;
    el('history-search-form').onsubmit = e => {
      e.preventDefault();
      this.query = el('history-query').value.trim();
      this.offset = 0;
      this.refresh();
    };
    el('history-refresh').onclick = () => this.refresh();
    el('history-prev').onclick = () => {
      this.offset = Math.max(0, this.offset - this.limit);
      this.refresh();
    };
    el('history-next').onclick = () => {
      this.offset += this.limit;
      this.refresh();
    };
    el('history-clear').onclick = async () => {
      if (!confirm('确定要清空所有识别历史吗？')) return;
      try {
        await api('/api/history/clear', { confirmed: true });
        this.offset = 0;
        await this.refresh();
        setStatus(el('history-status'), '历史记录已清空', 'ok');
      } catch (e) {
        setStatus(el('history-status'), e.message, 'err');
      }
    };
    this.refresh();
  }
  async refresh() {
    try {
      setStatus(el('history-status'), '正在加载...');
      const r = await api('/api/history/list', {
        query: this.query,
        offset: this.offset,
        limit: this.limit
      });
      const list = el('history-list');
      list.innerHTML = '';
      const entries = r.entries || [];
      if (!entries.length) {
        const empty = document.createElement('div');
        empty.className = 'empty-hint';
        empty.textContent = this.query ? '未找到匹配的识别记录。' : '暂无识别历史。';
        list.appendChild(empty);
      } else {
        for (const item of entries) {
          list.appendChild(this.renderItem(item));
        }
      }
      el('history-prev').disabled = this.offset === 0;
      el('history-next').disabled = entries.length < this.limit;
      setStatus(el('history-status'), `第 ${Math.floor(this.offset / this.limit) + 1} 页，当前 ${entries.length} 条`);
    } catch (e) {
      setStatus(el('history-status'), e.message, 'err');
    }
  }
  renderItem(item) {
    const card = document.createElement('div');
    card.className = 'history-item';

    const meta = document.createElement('div');
    meta.className = 'history-meta';
    const time = document.createElement('span');
    const parsedDate = item.createdAt ? new Date(item.createdAt) : null;
    time.textContent = parsedDate && !Number.isNaN(parsedDate.getTime())
      ? parsedDate.toLocaleString()
      : (item.createdAt || '');
    const idTag = document.createElement('span');
    idTag.textContent = `#${item.id}`;
    meta.append(time, idTag);

    const textEl = document.createElement('div');
    textEl.className = 'history-text';
    textEl.textContent = item.text || '';

    const actions = document.createElement('div');
    actions.className = 'history-actions';

    const copyBtn = document.createElement('button');
    copyBtn.type = 'button';
    copyBtn.className = 'secondary';
    copyBtn.textContent = '复制';
    copyBtn.onclick = async () => {
      try {
        await navigator.clipboard.writeText(item.text || '');
        setStatus(el('history-status'), '已复制到剪贴板', 'ok');
      } catch {
        setStatus(el('history-status'), '复制失败，请手动选择文本', 'err');
      }
    };

    const editBtn = document.createElement('button');
    editBtn.type = 'button';
    editBtn.className = 'secondary';
    editBtn.textContent = '编辑';
    editBtn.onclick = () => {
      if (card.querySelector('textarea')) return;
      const editor = document.createElement('textarea');
      editor.rows = 3;
      editor.value = item.text || '';
      const saveBtn = document.createElement('button');
      saveBtn.type = 'button';
      saveBtn.textContent = '保存';
      const cancelBtn = document.createElement('button');
      cancelBtn.type = 'button';
      cancelBtn.className = 'secondary';
      cancelBtn.textContent = '取消';
      const editActions = document.createElement('div');
      editActions.className = 'history-actions';
      editActions.append(saveBtn, cancelBtn);
      textEl.hidden = true;
      actions.hidden = true;
      card.append(editor, editActions);
      cancelBtn.onclick = () => {
        editor.remove();
        editActions.remove();
        textEl.hidden = false;
        actions.hidden = false;
      };
      saveBtn.onclick = async () => {
        const nextText = editor.value.trim();
        if (!nextText) {
          setStatus(el('history-status'), '文本不能为空', 'err');
          return;
        }
        try {
          await api('/api/history/update', { id: item.id, text: nextText });
          await this.refresh();
          setStatus(el('history-status'), '记录已更新', 'ok');
        } catch (e) {
          setStatus(el('history-status'), e.message, 'err');
        }
      };
    };

    const delBtn = document.createElement('button');
    delBtn.type = 'button';
    delBtn.className = 'secondary';
    delBtn.textContent = '删除';
    delBtn.onclick = async () => {
      try {
        await api('/api/history/delete', { id: item.id });
        await this.refresh();
        setStatus(el('history-status'), '记录已删除', 'ok');
      } catch (e) {
        setStatus(el('history-status'), e.message, 'err');
      }
    };

    actions.append(copyBtn, editBtn, delBtn);
    card.append(meta, textEl, actions);
    return card;
  }
}

customElements.define('zenny-chat', ZennyChat);
customElements.define('zenny-history', ZennyHistory);
customElements.define('zenny-settings', ZennySettings);
customElements.define('zenny-provider', ZennyProvider);
customElements.define('zenny-recorder', ZennyRecorder);

for (const btn of document.querySelectorAll('.tab-btn')) {
  btn.onclick = () => {
    for (const b of document.querySelectorAll('.tab-btn')) {
      const active = b === btn;
      b.classList.toggle('active', active);
      b.setAttribute('aria-selected', String(active));
    }
    btn.classList.remove('updated');
    for (const p of document.querySelectorAll('.tab-panel')) {
      p.hidden = p.id !== btn.dataset.tab;
    }
    if (btn.dataset.tab === 'history-tab') {
      document.querySelector('zenny-history')?.refresh();
    }
  };
}
</script>
</body>
</html>)ZENNY";

inline const std::string &webUi()
{
    static const std::string html = std::string(webUiHead) +
                                    std::string(webUiScript) +
                                    std::string(webUiScriptTail);
    return html;
}
} // namespace zenny::core
