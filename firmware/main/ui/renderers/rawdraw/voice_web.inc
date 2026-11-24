R"VOICE(<!doctype html>
<html lang="zh-Hans"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer"><title>语音服务 · NOTE4C</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f5f2ea;color:#251f1a;font:16px/1.55 system-ui,sans-serif}main{max-width:620px;margin:auto;padding:24px 20px}a{color:#7d2924}h1,h2{font-family:"Songti SC",serif;margin:.45em 0}h1{font-size:32px;border-bottom:3px solid;padding-bottom:10px}h2{font-size:22px}section{margin:18px 0;background:#fffdf8;border:1px solid #bdb1a4;padding:16px}label{display:block;margin:12px 0 4px;font-weight:600}input:not([type=checkbox]),select{width:100%;padding:9px;background:#fff;border:1px solid #8e8173;color:#28221d;font:inherit;border-radius:4px}input:disabled{background:#eee9e0}p{margin:.6em 0}small{display:block;color:#594f46}button{border:1px solid #8e8173;background:#fffdf8;color:#30251f;border-radius:4px;padding:9px 14px;font:inherit;cursor:pointer}button.primary{background:#802d26;color:white;border-color:#802d26}button:disabled{opacity:.55}button:focus-visible,input:focus-visible,select:focus-visible,a:focus-visible{outline:2px solid #a74635;outline-offset:2px}.actions{display:flex;gap:10px;flex-wrap:wrap}[hidden]{display:none!important}#result{min-height:24px;font-weight:600}
</style></head><body><main>
<nav><a href="/">设备首页</a></nav><h1>语音服务</h1>
<p id="result" role="status" aria-live="polite">正在连接设备…</p>
<section id="pair" hidden><h2>在设备上开启配置热点</h2><p>打开设备的「设置 → 语音配置热点」，手机连接 InkScreen-AP，输入墨水屏上的本次密码，再在浏览器打开 http://192.168.4.1/voice。</p><p>手机提示无互联网时，选择保持连接。</p></section>
<form id="form" autocomplete="off" hidden><section><label for="mode">连接方式</label><select id="mode"><option value="cloud">直连云端</option><option value="mock">局域网模拟服务</option></select>
<small id="modeHelp"></small><label for="audio">语音服务地址</label><input id="audio" type="url" required maxlength="240" autocapitalize="none" spellcheck="false">
<div id="audioSecret"><label for="audioKey">语音 API 密钥</label><input id="audioKey" type="password" autocomplete="new-password" maxlength="512" spellcheck="false"></div>
</section><section><h2>整理为待办</h2><label for="chat">对话服务地址</label><input id="chat" type="url" required maxlength="240" autocapitalize="none" spellcheck="false">
<label for="model">对话模型</label><input id="model" required maxlength="96" autocapitalize="none" spellcheck="false">
<div id="chatSecret"><label><input id="share" type="checkbox"> 同一服务共用语音密钥</label><label for="chatKey">对话 API 密钥</label><input id="chatKey" type="password" autocomplete="new-password" maxlength="512" spellcheck="false"></div>
</section><section><h2>到期提醒</h2><label><input id="cacheReminders" type="checkbox"> 预先合成提醒语音</label>
<small>联网时，设备会把未来 24 小时内有时刻的事项标题和时间发给语音服务，包括网页添加的事项。缓存可供断网播放。关闭后，到点使用本机提示音。</small></section><small>密钥只写入设备。地址相同时留空会保留原密钥。更改地址请重新填写。设备本机 Flash 的保护取决于其加密配置。</small>
<p class="actions"><button id="save" class="primary" type="submit">保存配置</button><button id="clear" type="button">清除配置和密钥</button></p>
</form></main><script>
'use strict';
const el=id=>document.getElementById(id),defaults='https://api.deepseek.com';
let token='',saved=null;
function sync(){
  const mock=el('mode').value==='mock';
  el('audio').readOnly=!mock;
  el('audioSecret').hidden=mock; el('chatSecret').hidden=mock;
  let same=false;try{same=new URL(el('audio').value).origin===new URL(el('chat').value).origin}catch(e){}
  if(mock||!same)el('share').checked=false;
  el('share').disabled=mock||!same;el('chatKey').disabled=mock||el('share').checked;
  el('modeHelp').textContent=mock?'填写电脑的私网 IPv4 地址和端口，两项均使用 HTTP。模拟服务不携带密钥。':'语音识别和朗读使用 DeepSeek，对话可填写支持聊天接口的 HTTPS 服务。';
}
function loadFields(j){
  saved=j;token=j.csrf;
  el('cacheReminders').checked=j.cache_reminders;
  el('mode').value=j.mock?'mock':'cloud';el('audio').value=j.audio_base;el('chat').value=j.chat_base;el('model').value=j.chat_model;
  el('audioKey').value='';el('chatKey').value='';
  el('audioKey').placeholder=j.has_audio_key?'已设置，留空保留':'填写 API 密钥';
  el('chatKey').placeholder=j.has_chat_key?'已设置，留空保留':'填写 API 密钥';
  el('share').checked=!j.configured&&!j.mock;sync();
  el('save').disabled=j.unreadable;el('clear').disabled=!j.configured&&!j.unreadable;
}
async function load(message){
  const r=await fetch('/api/voice/settings',{headers:{'X-Note4c-Voice':'1'},cache:'no-store'});
  if(r.status===403){const j=await r.json();el('pair').hidden=false;el('form').hidden=true;el('result').textContent=j.error;return}
  if(!r.ok)throw Error('读取配置失败');const j=await r.json();loadFields(j);
  el('form').hidden=false;el('pair').hidden=true;
  el('result').textContent=j.unreadable?'原有配置读取失败，可清除后重新填写。':message||(j.configured?'设备已有配置':'首次设置');
}
el('mode').onchange=()=>{
  const mock=el('mode').value==='mock',reuse=saved&&saved.mock===mock;
  const base=mock?'':defaults;el('audio').value=reuse?saved.audio_base:base;el('chat').value=reuse?saved.chat_base:base;
  el('audio').placeholder='http://192.168.1.10:8787';el('chat').placeholder=el('audio').placeholder;
  el('audioKey').value='';el('chatKey').value='';el('share').checked=!mock&&el('audio').value===el('chat').value;sync();
};
el('chat').oninput=sync;el('audio').oninput=sync;el('share').onchange=sync;
async function write(body,message){
  el('save').disabled=true;el('clear').disabled=true;
  try {
    const r=await fetch('/api/voice/settings',{method:'POST',headers:{'Content-Type':'application/json','X-Note4c-Voice':'1','X-Note4c-CSRF':token},body:JSON.stringify(body)});
    const j=await r.json();if(!r.ok||!j.ok)throw Error(j.error||'未能写入设备');
    el('audioKey').value='';el('chatKey').value='';await load(message);
  }catch(e){el('result').textContent=e.message||'设备未响应';el('save').disabled=saved.unreadable;el('clear').disabled=!saved.configured&&!saved.unreadable}
}
el('form').onsubmit=e=>{
  e.preventDefault();const mock=el('mode').value==='mock';
  write({op:'save',mock,cache_reminders:el('cacheReminders').checked,audio_base:el('audio').value.trim(),chat_base:el('chat').value.trim(),chat_model:el('model').value.trim(),audio_key:mock?'':el('audioKey').value,chat_key:mock||el('share').checked?'':el('chatKey').value,use_audio_key:!mock&&el('share').checked},'配置已保存到设备');
};
el('clear').onclick=()=>{if(confirm('清除本机的语音配置及两项密钥？'))write({op:'clear'},'语音配置已清除')};
load('').catch(()=>{el('result').textContent='设备未响应，请检查热点连接后刷新。'});
</script></body></html>)VOICE"
