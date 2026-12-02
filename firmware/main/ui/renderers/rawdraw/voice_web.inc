R"VOICE(<!doctype html>
<html lang="zh-Hans"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer"><title>语音服务 · NOTE4C</title>
<style>
*{box-sizing:border-box}[hidden]{display:none!important}body{margin:0;font:16px/1.5 system-ui,sans-serif}form,#result{max-width:720px}label{display:block;margin:10px 0 4px;font-size:14px;font-weight:600}input:not([type=checkbox]),select{width:100%;max-width:100%;padding:7px 9px;background:white;border:1px solid;color:inherit;font:inherit}input:disabled{background:#eee9e0}input[type=checkbox]{accent-color:#9e3328}small{display:block;color:#60584e;margin:5px 0;font-size:14px;overflow-wrap:anywhere}button{border:1px solid #a99f90;background:#fffdf8;color:inherit;border-radius:3px;padding:8px 14px;font:inherit;cursor:pointer}.primary{background:#9d2923;color:white}button:disabled{opacity:.55}:focus-visible{outline:2px solid #a74635;outline-offset:2px}.pair{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:0 16px}.manage-card h2+.model-section{margin-top:14px}.model-section+.model-section{margin-top:20px;border-top:1px solid #d2cabd;padding-top:16px}.model-section h3{margin-top:14px}#result,#feedback{font-size:14px;color:#852820}#formNote{margin-top:12px}@media(max-width:540px){.pair{grid-template-columns:1fr}}
)VOICE"
#include "management_nav_css.inc"
R"VOICE(</style><script src="/manage.js"></script></head><body><main>
<header class="manage-header"><a class="manage-home" href="/">设备管理</a><h1>语音服务</h1></header>
<p id="result" role="status" aria-live="polite">正在连接设备…</p>

<form id="form" autocomplete="off" hidden>
<section class="manage-card"><h2>连接设置</h2><div class="pair"><div><label for="mode">连接方式</label><select id="mode"><option value="cloud">直连云端</option><option value="mock">局域网模拟服务</option></select></div>
<div><label for="format">地址格式</label><select id="format"><option value="base">基础地址 · 自动补全路径</option><option value="full">完整 URL · 原样请求</option></select></div></div>
<small id="modeHelp"></small></section>
<section class="manage-card"><h2>AI 服务</h2>
<div class="model-section"><h3>对话模型</h3><small>将转写整理为待办和日程，使用支持 JSON 输出的 Chat Completions 接口。</small><div class="pair"><div><label for="chat" id="chatLabel">对话基础地址</label><input id="chat" type="url" required maxlength="240" autocapitalize="none" spellcheck="false"></div>
<div><label for="model">对话模型 ID</label><input id="model" required maxlength="96" autocapitalize="none" spellcheck="false"></div></div>
<div id="chatSecret"><label for="chatKey">对话 API 密钥</label><input id="chatKey" type="password" autocomplete="new-password" maxlength="512" spellcheck="false"></div></div>
<div class="model-section"><h3>语音转写</h3><label for="asrProtocol">转写接口协议</label><select id="asrProtocol"><option value="deepseek">DeepSeek 语音工具</option><option value="openai">OpenAI Audio 兼容</option></select>
<div class="pair"><div><label for="audio" id="audioLabel">转写基础地址</label><input id="audio" type="url" required maxlength="240" autocapitalize="none" spellcheck="false"></div><div id="asrFields" hidden><label for="asrModel">转写模型 ID</label><input id="asrModel" maxlength="96" placeholder="例如 whisper-1" spellcheck="false" autocapitalize="none"></div></div>
<small id="asrHint"></small><div id="audioSecret"><label id="shareOption" hidden><input id="share" type="checkbox"> 沿用上方的对话密钥</label><div id="audioKeyField"><label for="audioKey">转写 API 密钥</label><input id="audioKey" type="password" autocomplete="new-password" maxlength="512" spellcheck="false"></div></div></div>
<div class="model-section"><h3>语音合成</h3><label for="ttsProtocol">合成接口协议</label><select id="ttsProtocol"><option value="deepseek">DeepSeek 语音工具</option><option value="openai">OpenAI Audio 兼容</option></select>
<label for="speech" id="speechLabel">合成基础地址</label><input id="speech" type="url" maxlength="240" autocapitalize="none" spellcheck="false">
<div id="ttsFields" class="pair" hidden><div><label for="ttsModel">合成模型 ID</label><input id="ttsModel" maxlength="96" placeholder="例如 tts-1" autocapitalize="none" spellcheck="false"></div><div><label for="ttsVoice">音色 ID</label><input id="ttsVoice" maxlength="96" placeholder="例如 alloy" autocapitalize="none" spellcheck="false"></div></div>
<small id="ttsHint"></small><div id="speechSecret" hidden><label for="speechKey">合成 API 密钥</label><input id="speechKey" type="password" autocomplete="new-password" maxlength="512" spellcheck="false"></div></div></section>
<section class="manage-card"><h2>到期提醒</h2><label for="cacheHours">提前缓存提醒语音</label><select id="cacheHours"><option value="0">关闭</option><option value="1">未来 1 小时</option><option value="3">未来 3 小时</option><option value="6">未来 6 小时</option><option value="12">未来 12 小时</option><option value="24">未来 1 天</option><option value="48">未来 2 天</option><option value="72">未来 3 天</option></select>
<small>提前缓存使用已有网络。选用「语音播报」的事项到期时优先播放缓存，缺少缓存会立即联网，将标题和时间发给合成服务。合成失败会播放机内提示音。关闭提前缓存仍可现场播报。</small><small id="space" hidden></small></section><small id="formNote">密钥只写入设备。地址相同时留空会保留原密钥。更改地址请重新填写。设备本机 Flash 的保护取决于其加密配置。</small>
<p class="actions"><button id="save" class="primary" type="submit">保存配置</button><button id="clear" type="button">清除配置和密钥</button></p><p id="feedback" role="status"></p>
</form></main><script>
'use strict';
const el=id=>document.getElementById(id),defaults='https://api.deepseek.com';
let saved=null;
function sync(){
  const mock=el('mode').value==='mock';
  const full=el('format').value==='full';
  const asr=el('asrProtocol').value==='openai', tts=el('ttsProtocol').value==='openai';
  el('audioLabel').textContent=full?'转写完整 URL':'转写基础地址';el('chatLabel').textContent=full?'对话完整 URL':'对话基础地址';
  el('speechLabel').textContent=full?'合成完整 URL':'合成基础地址（留空沿用转写地址）';
  el('asrFields').hidden=!asr;el('asrModel').required=asr;el('asrModel').disabled=!asr;
  el('ttsFields').hidden=!tts;el('ttsModel').required=el('ttsVoice').required=tts;el('ttsModel').disabled=el('ttsVoice').disabled=!tts;
  el('speech').required=full&&Number(el('cacheHours').value)>0;
  const suffix=paths();
  el('asrHint').textContent=(full?'':('自动补全 '+suffix.audio+'。'))+(asr?'发送 WAV 和模型 ID，读取 JSON 中的文字。':'模型由服务端选择，直接发送 WAV。');
  const origin=id=>{try{return new URL(el(id).value).origin}catch{return ''}};
  const audioOrigin=origin('audio'),speechOrigin=origin('speech')||(!full&&!el('speech').value?audioOrigin:'');
  const separate=!!speechOrigin&&!!audioOrigin&&speechOrigin!==audioOrigin;
  el('ttsHint').textContent=(full?'如需语音播报，请填写合成 URL。':('自动补全 '+suffix.speech+'。'))+'提醒音频须返回 24 kHz 单声道 PCM。'+
    (!mock&&speechOrigin&&audioOrigin?(separate?'合成使用单独的密钥。':'合成沿用转写密钥。'):'');
  el('speechSecret').hidden=mock||!separate;
  el('audioSecret').hidden=mock; el('chatSecret').hidden=mock;
  const same=!mock&&!!audioOrigin&&audioOrigin===origin('chat');
  if(!same)el('share').checked=false;
  el('shareOption').hidden=el('share').disabled=!same;
  el('chatKey').disabled=mock;el('audioKeyField').hidden=el('share').checked;
  el('audioKey').disabled=mock||el('share').checked;
  if(!mock&&saved){
    const current=endpoints(el('audio').value,el('chat').value,el('speech').value,full,suffix);
    const old=endpoints(saved.audio_base,saved.chat_base,saved.tts_url||'',saved.full_urls,paths(saved.asr_protocol||'deepseek',saved.tts_protocol||'deepseek'));
    const retained=(id,hasKey)=>!saved.mock&&hasKey&&current[id]&&current[id]===old[id];
    el('audioKey').placeholder=retained('audio',saved.has_audio_key)?'已设置，留空保留':'填写转写密钥';
    el('chatKey').placeholder=retained('chat',saved.has_chat_key)?'已设置，留空保留':'填写对话密钥';
    el('speechKey').placeholder=retained('speech',saved.has_speech_key??saved.has_tts_key)?'已设置，留空保留':'填写合成密钥';
  }
  el('modeHelp').textContent=mock?'填写电脑的私网 IPv4 地址和端口，三个服务均使用 HTTP。模拟服务不携带密钥。':'云端使用 HTTPS。完整 URL 会原样请求，可包含自定义路径和查询参数。';
}
function loadFields(j){
  saved=j;addressDrafts={};el('asrProtocol').value=j.asr_protocol||'deepseek';el('ttsProtocol').value=j.tts_protocol||'deepseek';
  el('asrModel').value=j.asr_model||'';el('ttsModel').value=j.tts_model||'';el('ttsVoice').value=j.tts_voice||'';
  el('format').value=j.full_urls?'full':'base';el('speech').value=j.tts_url||'';el('speechKey').value='';
  const space=el('space');
  space.hidden=!(j.storage_total>0&&Number.isFinite(j.storage_free));
  if(!space.hidden)space.textContent='共享文件区可用 '+(j.storage_free/1048576).toFixed(2)+' MiB，共 '+(j.storage_total/1048576).toFixed(2)+' MiB。';
  el('cacheHours').value=String(j.cache_hours ?? (j.cache_reminders ? 24 : 0));
  el('mode').value=j.mock?'mock':'cloud';el('audio').value=j.audio_base;el('chat').value=j.chat_base;el('model').value=j.chat_model;
  el('audioKey').value='';el('chatKey').value='';
  el('share').checked=!j.mock&&(j.shared_key||!j.configured);sync();
  el('save').disabled=j.unreadable;el('clear').disabled=!j.configured&&!j.unreadable;
}
async function load(message){
  const r=await manageFetch('/api/voice/settings',{headers:{'X-Note4c-Voice':'1'},cache:'no-store'});
  if(!r.ok)throw Error('读取配置失败');const j=await r.json();loadFields(j);
  el('form').hidden=false;
  if(message&&!j.unreadable)manageSaved(el('result'),message);else el('result').textContent=j.unreadable?'原有配置读取失败，可清除后重新填写。':j.configured?'设备已有配置':'首次设置';
}
function paths(asr=el('asrProtocol').value,tts=el('ttsProtocol').value){return {audio:asr==='openai'?'/audio/transcriptions':'/v1/tools/asr',chat:'/chat/completions',speech:tts==='openai'?'/audio/speech':'/v1/tools/tts'}}
function endpoints(audio,chat,speech,full,suffix){
  const url=(value,path)=>value?value.replace(/\/$/,'')+path:'';
  return full?{audio,chat,speech}:{audio:url(audio,suffix.audio),chat:url(chat,suffix.chat),speech:url(speech||audio,suffix.speech)};
}
let addressDrafts={};
el('format').onchange=()=>{
  const full=el('format').value==='full',old=full?'base':'full',next=el('format').value;
  const previous={};for(const id of ['audio','chat','speech'])previous[id]=el(id).value;
  addressDrafts[old]=previous;
  for(const [id,path] of Object.entries(paths())){
    const value=previous[id]||(full&&id==='speech'?previous.audio:'');
    el(id).value=addressDrafts[next]?.[id]??(full?(value?value.replace(/\/$/,'')+path:''):(value.endsWith(path)?value.slice(0,-path.length):''));
  }
  sync();
};
el('mode').onchange=()=>{
  const mock=el('mode').value==='mock',reuse=saved&&saved.mock===mock;
  addressDrafts={};el('format').value=reuse&&saved.full_urls?'full':'base';el('speech').value=reuse?saved.tts_url||'':'';el('speechKey').value='';
  const base=mock?'':defaults;el('audio').value=reuse?saved.audio_base:base;el('chat').value=reuse?saved.chat_base:base;
  el('audio').placeholder='http://192.168.1.10:8787';el('chat').placeholder=el('audio').placeholder;
  el('audioKey').value='';el('chatKey').value='';el('share').checked=!mock&&(reuse?saved.shared_key:el('audio').value===el('chat').value);sync();
};
for(const [selector,id] of [['asrProtocol','audio'],['ttsProtocol','speech']]){
  el(selector).onchange=()=>{
    if(el('format').value==='base'&&addressDrafts.full)delete addressDrafts.full[id];
    sync();
  };
}
for(const id of ['chat','audio','speech'])el(id).oninput=()=>{
  if(el('format').value==='base'&&addressDrafts.full){
    if(id==='audio'&&!el('speech').value){
      const inherited=(addressDrafts.base?.audio||'').replace(/\/$/,'')+paths().speech;
      if(addressDrafts.full.speech===inherited)delete addressDrafts.full.speech;
    }
    delete addressDrafts.full[id];
  }else if(addressDrafts.base&&el(id).value.endsWith(paths()[id])){
    delete addressDrafts.base[id];
  }
  sync();
};
el('cacheHours').onchange=el('share').onchange=sync;
async function write(body,message){
  if(el('form').dataset.busy)return;el('form').dataset.busy='1';
  el('save').disabled=true;el('clear').disabled=true;el('feedback').textContent='正在保存…';
  try {
    const r=await manageFetch('/api/voice/settings',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
    const j=await r.json();if(!r.ok||!j.ok)throw Error(j.error||'未能写入设备');
    el('audioKey').value='';el('chatKey').value='';el('speechKey').value='';
    try{await load('');manageSaved(el('feedback'),message)}
    catch{el('feedback').textContent=message+'，请刷新页面读取最新配置。'}
  }catch(e){el('feedback').textContent=e.message||'设备未响应';el('save').disabled=saved.unreadable;el('clear').disabled=!saved.configured&&!saved.unreadable}
  finally{delete el('form').dataset.busy}
}
el('form').onsubmit=e=>{
  e.preventDefault();const mock=el('mode').value==='mock';
  write({op:'save',mock,asr_protocol:el('asrProtocol').value,tts_protocol:el('ttsProtocol').value,asr_model:el('asrModel').value.trim(),tts_model:el('ttsModel').value.trim(),tts_voice:el('ttsVoice').value.trim(),full_urls:el('format').value==='full',tts_url:el('speech').value.trim(),tts_key:el('speechSecret').hidden?'':el('speechKey').value,cache_hours:Number(el('cacheHours').value),audio_base:el('audio').value.trim(),chat_base:el('chat').value.trim(),chat_model:el('model').value.trim(),audio_key:mock||el('share').checked?'':el('audioKey').value,chat_key:mock?'':el('chatKey').value,use_chat_key:!mock&&el('share').checked},'配置已保存到设备');
};
el('clear').onclick=()=>{if(confirm('清除本机的语音配置和已保存的密钥？'))write({op:'clear'},'语音配置已清除')};
load('').catch(()=>{el('result').textContent='设备未响应，请检查设备连接后刷新。'});
</script></body></html>)VOICE"
