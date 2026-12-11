R"PLANNER(<!doctype html>
<html lang="zh-Hans"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<link rel="icon" href="data:,"><title>日程管理 · NOTE4C</title><script src="/manage.js"></script>
<style>
*{box-sizing:border-box}
body{margin:0;background:#f5f2ea;color:#241f1b;font:16px/1.5 "Work Sans",system-ui,sans-serif}
main{max-width:650px;margin:0 auto;padding:20px}
header,nav,.actions,.summary,.dates,.task{display:flex;align-items:center;gap:12px}
header,.summary{justify-content:space-between}
header{border-bottom:3px solid;padding:7px 0 12px}
h1,h2{margin:0;font-family:"Songti SC","Noto Serif CJK SC",serif;line-height:1.3}
h1{font-size:clamp(27px,6vw,40px)}h2{font-size:20px}p{margin:8px 0}
a{color:inherit;text-underline-offset:4px}
form{margin:22px 0 18px;padding:18px;background:#fffdf8;border:1px solid #d2cabd;border-top:4px solid #ab3027}
label{display:block;margin:10px 0 0;font-size:14px;font-weight:600}
.dates{align-items:end;flex-wrap:wrap}.dates label{flex:1;min-width:140px}
[hidden]{display:none!important}
input,button,select{font:inherit;color:inherit}
select,input:not([type=checkbox]):not([type=radio]){width:100%;max-width:100%;margin-top:4px;min-height:42px;padding:7px 9px;border:1px solid #a99f90;border-radius:3px;background:white}
button{background:#fffdf8;border:1px solid #a99f90;border-radius:3px;padding:6px 12px;cursor:pointer}
button:disabled{opacity:.55}.primary{background:#9d2923;color:white;border-color:#9d2923}
.actions{margin-top:14px}.summary span,small,time{color:#60584e;font-size:14px}
.task{padding:10px 0;border-bottom:1px solid #d4cdc0;align-items:start}.task input{width:20px;height:20px;margin:4px 2px;accent-color:#9d2923}
.item{flex:1;min-width:0}.item strong{display:block;overflow-wrap:anywhere}
.done strong{color:#6f685f;text-decoration:line-through}.task button{padding:4px 8px;font-size:14px}
#status{min-height:1.5em;color:#852820;font-size:14px}footer{margin-top:25px;border-top:1px solid #d2cabd;padding-top:12px}
#history{margin-top:14px}#history summary{padding:8px 0;font-weight:600;cursor:pointer}
#clock-state{margin:6px 0;font-variant-numeric:tabular-nums}

:root{--ink:#24251f;--accent:#9e3328;--paper:#f6f4ed}body{background:var(--paper);color:var(--ink)}
main{max-width:1020px;margin:0 auto;padding:26px clamp(16px,4vw,40px) 48px}header{border-top:7px solid var(--ink);border-bottom:0;padding:17px 0}header a{font-size:14px}

.workspace{display:grid;grid-template-columns:minmax(0,1.2fr) minmax(260px,.8fr);gap:26px;align-items:start}.records{grid-column:1;grid-row:1}.item-form{grid-column:2;grid-row:1;margin:0}.summary,.bar,.buttons{display:flex;gap:10px;align-items:center;justify-content:space-between}.buttons{justify-content:flex-start;flex-wrap:wrap}.event,.task{padding:14px 0;border-bottom:1px solid #d8d4c8}.event{display:grid;gap:6px}button{min-height:38px}.task input{flex:none;width:23px;height:23px;cursor:pointer}.task{flex-wrap:wrap}.item{min-width:120px}fieldset{border:0;padding:0;min-width:0}.advanced,#graph-subscription-panel{margin:14px 0;border-top:1px solid #d2cabd;padding-top:12px}summary{cursor:pointer;font-weight:600}
#sync-panel{max-width:720px}#sync-panel form{margin-top:10px}#status:empty{min-height:0;margin:14px 0}#graph-sources select{max-width:100%}.dates{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:0 12px}.dates label,.workspace>*{min-width:0!important}input[type=date],input[type=time]{min-width:0;-webkit-appearance:none;appearance:none}.summary,.bar{flex-wrap:wrap}#outlook-code{letter-spacing:.08em}input[type=checkbox],input[type=radio]{accent-color:var(--accent)}
@media(max-width:680px){main{padding:12px 14px 32px}.workspace{display:flex;flex-direction:column;gap:18px}.workspace>*{width:100%}.records{order:1}.item-form{order:2}.task button{min-height:40px}.dates label{min-width:118px}}
)PLANNER"
#include "management_nav_css.inc"
R"PLANNER(</style></head><body><main>
<header class="manage-header"><a class="manage-home" href="/">设备管理</a><h1>日程管理</h1></header>
<nav class="tabs" aria-label="日程管理"><a href="#tasks">待办编辑</a><a href="#calendar">日历编辑</a><a href="#sync">同步设置</a></nav>
<p id="status" role="status" aria-live="polite"></p>
<p hidden id="calendar-view-link"><a href="#calendar-local">查看保存在本机的其他日程</a></p>
<section id="items-panel" class="workspace" hidden>
<form id="editor" class="item-form"><h2 id="form-title">添加事项</h2>
<label>事项<input id="title" type="text" required maxlength="120" autocomplete="off" placeholder="待办内容"></label>
<input id="kind" type="hidden" value="todo">
<div class="dates"><label>日期<input id="date" type="date" min="0001-01-01" max="9999-12-31"></label>
<label><span id="time-label">提醒时间（可选）</span><input id="time" type="time"></label></div>
<label><input id="interval" type="checkbox" aria-controls="ends"> 设置结束时间</label>
<div id="ends" class="dates" hidden><label><span id="end-day-label">结束日期</span><input id="end-date" type="date" min="0001-01-01" max="9999-12-31"></label>
<label id="end-clock">结束时间<input id="end-time" type="time"></label></div>
<div class="actions"><button id="save" class="primary" type="submit" disabled>保存事项</button><button id="cancel" type="button" hidden>取消编辑</button></div></form>
<section class="records"><div class="summary"><h2 id="list-title">待办列表</h2><div class="buttons"><button type="button" id="batch-toggle" aria-expanded="false">批量处理</button><button type="button" id="new-item">新建</button> <button id="reload">刷新</button></div></div>
<p><small id="sync-status"></small> <button id="sync" hidden>立即同步</button></p>
<div id="batch-bar" class="advanced" hidden><label>批量操作<select id="batch-mode">
<option value="check">标为完成</option><option value="reopen">改为未完成</option><option value="receipt">核对待办回执</option><option value="remove">删除待办</option></select></label>
<p id="batch-hint"></p><div class="buttons"><button id="batch-all">全选可见项</button><button class="primary" id="batch-save" disabled>处理所选</button></div></div>
<div id="tasks"></div>
<details id="history" hidden><summary id="history-label"></summary><div id="older"></div></details>
</section></section><section id="sync-panel" hidden><h2>同步服务</h2>
<form id="service-form" class="manage-card"><fieldset disabled id="service-fields">
<label>日历服务<select id="calendar"><option value="none">不同步</option><option value="outlook">Outlook</option><option value="caldav">CalDAV 日历</option></select></label>
<div id="dav-event-fields"><label>日历服务器或集合地址<input id="calendar_url" type="url" placeholder="https://…/calendar/"></label>
<label>日历账号<input id="calendar_user" autocomplete="off"></label><label>日历专用密码<input id="calendar_password" type="password" autocomplete="new-password"></label>
<small>首次连接请先保存地址和账号，再查找可订阅的日历。</small><div class="action-row"><button type="button" id="find-calendar">查找日历集合</button></div><div id="dav-calendars" class="advanced" hidden><h3>订阅的日历</h3><small>为每份日历选择用途。要从设备新建日程，请指定一个可写的日历。</small><div id="dav-calendar-rows"></div></div></div>
<label>待办服务<select id="reminder"><option value="none">不同步</option><option value="official">极趣云官方待办</option><option value="caldav">CalDAV 待办</option><option value="dida">滴答清单</option></select></label>
<div id="dav-todo-fields"><label>待办集合地址<input id="todo_url" type="url" placeholder="https://…/tasks/"></label>
<label>待办账号<input id="todo_user" autocomplete="off"></label><label>待办专用密码<input id="todo_password" type="password" autocomplete="new-password"></label>
<div class="action-row"><button type="button" id="find-todo">查找待办集合</button></div><select aria-label="可用待办集合" id="choices-todo" hidden></select></div>
<div id="dida-fields"><label>滴答清单项目 ID<input id="project" autocomplete="off" aria-describedby="project-help" autocapitalize="none" spellcheck="false"></label><small id="project-help">填写普通清单的项目 ID，暂不支持收集箱（inbox）。</small><label>滴答 API Token<input id="token" type="password" autocomplete="new-password"></label><label><input type="checkbox" id="dida_ranges" aria-describedby="dida-ranges-help"> 滴答会员：同步时间段</label><small id="dida-ranges-help">时间段是滴答会员功能，免费账号只保存一个时刻。关闭时按开始时刻同步；开启时写入起止时间。设备新建的定时待办都在开始时提醒，起止时间始终保存在设备上。</small></div>
<p><small id="credential-help">更换服务、清单或选「不同步」后，设备会清除这一类的旧连接。设备上的事项和原云端内容会保留，切回需重新配置。</small></p>
<label><input type="checkbox" id="mirror"> 将有起止时间的待办同时写入日历</label>
<details class="advanced"><summary>高级设置 · 已完成事项清理</summary>
<label>待办保留期限<select id="reminder_days"></select></label><label id="reminder_days-field" hidden>待办保留天数<input id="reminder_days-custom" type="number" min="1" max="3650" step="1" value="30" disabled></label><label><input id="delete_tasks" type="checkbox"> 到期同步删除云端待办</label>
<label>日程保留期限<select id="calendar_days"></select></label><label id="calendar_days-field" hidden>日程保留天数<input id="calendar_days-custom" type="number" min="1" max="3650" step="1" value="30" disabled></label><label><input id="delete_events" type="checkbox"> 到期同步删除云端日程</label>
<small>默认仅清理设备。关联两个服务的事项，只有两边期限均届满并均允许删除时才处理云端。版本冲突、邀请或重复日程优先保留。</small>
</details><details class="advanced"><summary>自动同步频率</summary>
<label>待办检查间隔<select id="reminder_interval"></select></label><label>日历检查间隔<select id="calendar_interval"></select></label>
<small>按需连接时，设备在「定时联网」时校时，检查待办和日历的变更。手动同步、语音录入和缺少缓存的到期播报可立即联网，顺带处理到期的同步。按键编辑会留到下次连接。</small>
</details><details class="advanced"><summary>上传本机历史事项</summary>
<p><small>未完成待办和仍在进行或尚未开始的日程会自动合并。以下两项默认关闭，只影响从本机上传。</small></p>
<label><input type="checkbox" id="push_completed"> 也上传本机已完成待办</label>
<label><input type="checkbox" id="push_ended"> 也上传本机已结束日程</label>
</details><div class="actions"><button class="primary">保存同步设置</button></div>
</fieldset></form><p id="service-status" role="status"></p><section class="advanced" id="outlook-advanced"><h2>Outlook 账号</h2>
<label id="outlook-client-field">公共客户端应用 ID<input id="outlook-id" placeholder="xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" maxlength="36" autocapitalize="none" spellcheck="false"></label>
<div class="actions"><button type="button" id="outlook-save">保存应用 ID</button><button class="primary" type="button" id="outlook-login" hidden>开始微软授权</button><button type="button" id="outlook-forget" hidden>解除绑定</button></div>
<p id="outlook-result" role="status"></p><p id="outlook-flow" hidden>在<a id="outlook-link" target="_blank" rel="noopener noreferrer">微软验证页面</a>输入 <strong id="outlook-code"></strong> 并确认日历权限。</p></section><details id="graph-subscription-panel"><summary>Outlook 高级设置 · 订阅与同步范围</summary><form id="graph-subscriptions" class="manage-card">
<label>从今天起同步未来 <select id="graph-months" aria-label="日历滚动范围"></select></label>
<div id="graph-sources"></div><div class="actions"><button class="primary">保存订阅并同步</button> <button type="submit" name="reset">恢复默认订阅</button></div><p id="graph-result" role="status" aria-live="polite"></p><small id="graph-range" class="form-note"></small><small class="form-note" id="graph-coverage"></small></form></details>
<footer><h2>纪念日与资讯</h2><label>轮播间隔<select id="board-minutes"><option value="5">5 分钟</option><option value="10">10 分钟</option><option value="30">30 分钟</option><option value="60">1 小时</option><option value="120">2 小时</option></select></label><div class="actions"><button type="button" id="save-board">保存轮播间隔</button></div><p role="status" id="board-result"></p></footer>
<footer><h2>到期提醒</h2><label>提醒屏停留<select id="notice-seconds"></select></label>
<small class="form-note">从本条提醒开始全彩刷新时计时。若计时先结束，彩刷完成后收起。新提醒会优先显示，短按 BOOT 可收起整组。</small>
<div class="actions"><button type="button" id="save-notice">保存停留时间</button></div><p role="status" id="notice-result"></p></footer>
<footer><h2>时间与时区</h2><p id="clock-state">正在读取设备时间…</p>
<label>时区<select id="zone"></select></label>
<div class="actions"><button id="save-zone" type="button">保存时区</button></div>
<small>设备联网后自动校准时间，无需手动设置。时区为固定偏移，不随夏令时切换。</small></footer>
<details class="advanced" id="official-advanced"><summary>极趣云高级设置 · 绑定账号</summary><p>填写极趣云 API Key 和该账号名下的设备 ID。</p>
<label>设备 ID<input id="official-device" autocomplete="off" placeholder="AA:BB:CC:DD:EE:FF" maxlength="17"></label>
<label>API Key<input id="official-key" type="password" autocomplete="off" maxlength="512"></label>
<div class="actions"><button id="bind">保存绑定</button><button id="unbind">解除绑定</button></div><p id="official-result" role="status"></p></details>

</section><script>
'use strict';
const el=id=>document.getElementById(id);
const hold=el('notice-seconds');
for(const s of [10,30,60,120,180,300,600])hold.add(new Option(s<60?s+' 秒':s/60+' 分钟',s));
hold.add(new Option('不自动收起',0));
hold.value='120';
let holdEdited=false;
hold.onchange=()=>{holdEdited=true};
for(const id of ['reminder_interval','calendar_interval'])for(const [m,text] of [[10,'10 分钟'],[30,'30 分钟'],[60,'1 小时'],[360,'6 小时'],[720,'12 小时'],[1440,'每天'],[2880,'每两天'],[10080,'每周']])document.getElementById(id).add(new Option(text,m));
let serviceConfig=null,settingsBusy=false,outlookLinked=false;
const secretIds=['calendar_password','todo_password','token'];
const credentialIds=['calendar_url','calendar_user','todo_url','todo_user','project',...secretIds];
for(const id of ['reminder_days','calendar_days']){
 for(const [label,value] of [['一个自然月',-1],['永久保留',0],['1 天',1],['3 天',3],['7 天',7],['14 天',14],['30 天',30],['90 天',90],['一年',365]])
  el(id).add(new Option(label,value));
 el(id).add(new Option('自定义天数','custom'));
 el(id).onchange=()=>{
  const custom=el(id).value==='custom';
  el(id+'-field').hidden=!custom;el(id+'-custom').disabled=!custom;el(id+'-custom').required=custom;
 };
}
function showServices(){
 for(const [field,service] of [['push_completed','reminder'],['push_ended','calendar']]){
   const off=el(service).value==='none';el(field).disabled=off;
 }
 el('mirror').disabled=el('calendar').value==='none';
 el('delete_tasks').disabled=el('reminder').value==='none';
 el('delete_events').disabled=el('calendar').value==='none';
 el('dav-event-fields').hidden=el('calendar').value!=='caldav';el('dav-todo-fields').hidden=el('reminder').value!=='caldav';
 el('dida-fields').hidden=el('reminder').value!=='dida';
 el('outlook-advanced').hidden=el('calendar').value!=='outlook'||serviceConfig?.calendar!=='outlook';
 el('official-advanced').hidden=el('reminder').value!=='official'||serviceConfig?.reminder!=='official';
 el('graph-subscription-panel').hidden=!outlookLinked||el('calendar').value!=='outlook'||serviceConfig?.calendar!=='outlook';
}
el('calendar').onchange=el('reminder').onchange=showServices;
async function serviceRequest(body){
 const headers={};
 if(body){headers['Content-Type']='application/json';}
 const r=await manageFetch('/api/agenda/settings',{cache:'no-store',method:body?'POST':'GET',headers,body:body?JSON.stringify(body):undefined});
 const d=await r.json();if(!r.ok)throw Error(d.error||'读取同步设置失败');return d;
}
let davCalendars=[];
function renderDavCalendars(rows){
 davCalendars=rows;const list=el('dav-calendar-rows');list.replaceChildren();el('dav-calendars').hidden=!rows.length;
 const none=document.createElement('input');
 none.type='radio';none.name='dav-destination';none.checked=!rows.some(c=>c.destination);
 none.onchange=()=>rows.forEach(c=>c.destination=false);
 for(const c of rows){
   const label=document.createElement('label'),role=document.createElement('select');label.textContent=(c.name||c.url)+(c.can_create===false?'（不可新建）':'');
   for(const [v,text] of [[0,'不订阅'],[1,'可勾选日程 · 本机记录完成状态'],[4,'可勾选日程 · 与所选待办服务同步'],[3,'节日、生日与纪念日']])role.add(new Option(text,v));
   role.value=c.role;label.append(role);
   const dest=document.createElement('label'),radio=document.createElement('input');radio.type='radio';radio.name='dav-destination';
   radio.checked=c.destination;radio.disabled=c.can_create===false||![1,4].includes(c.role);
   dest.append(radio,' 新建日程写入此日历');list.append(label,dest);
   role.onchange=()=>{c.role=+role.value;radio.disabled=c.can_create===false||![1,4].includes(c.role);if(radio.disabled){c.destination=false;radio.checked=false;none.checked=!rows.some(v=>v.destination)}};
   radio.onchange=()=>rows.forEach(other=>other.destination=other===c);
 }
 const label=document.createElement('label');label.append(none,' 仅订阅，不指定写入日历');list.append(label);
}
function directCalendar(url){
 const fixed=url.trim().replace(/\/*$/,'/');return fixed==='/'?[]:[{url:fixed,name:'当前集合',role:1,destination:true}];
}
el('calendar_url').onchange=()=>renderDavCalendars(directCalendar(el('calendar_url').value));
el('calendar_user').onchange=()=>renderDavCalendars(directCalendar(el('calendar_url').value));
async function readServices(){
 serviceConfig=await serviceRequest();const d=serviceConfig;
 el('choices-todo').replaceChildren();el('choices-todo').hidden=true;
 renderDavCalendars(d.caldav_calendars?.length?d.caldav_calendars.map(c=>({...c})):directCalendar(d.calendar_url||''));
 if(d.reminder!=='official'){el('official-device').value='';el('official-key').value=''}
 if(d.calendar!=='outlook')el('outlook-id').value='';
 for(const [id,fallback] of [['reminder_interval',30],['calendar_interval',1440]])el(id).value=d[id]??fallback;
 for(const id of ['push_completed','push_ended'])el(id).checked=!!d[id];
 for(const id of ['calendar','reminder','reminder_days','calendar_days',...credentialIds]){
  el(id).value=secretIds.includes(id)?'':d[id]??'';
  if(id==='reminder_days'||id==='calendar_days'){
   if(el(id).selectedIndex<0){el(id).value='custom';el(id+'-custom').value=d[id];}
   el(id).onchange();
  }

 }
 for(const id of ['mirror','delete_tasks','delete_events','dida_ranges'])el(id).checked=!!d[id];
 for(const id of secretIds)el(id).placeholder=d[id+'_set']?'已保存，留空沿用':'';

 el('service-fields').disabled=false;showServices();
}

el('service-form').onsubmit=async e=>{
 e.preventDefault();if(!serviceConfig||settingsBusy)return;settingsBusy=true;
 const body={version:serviceConfig.version,reminder_interval:+el('reminder_interval').value,calendar_interval:+el('calendar_interval').value};
 for(const id of ['calendar','reminder',...credentialIds])body[id]=el(id).value.trim();
 for(const id of ['reminder_days','calendar_days'])body[id]=Number(el(id).value==='custom'?el(id+'-custom').value:el(id).value);
 for(const id of ['mirror','delete_tasks','delete_events','dida_ranges'])body[id]=el(id).checked;
 for(const id of ['push_completed','push_ended'])body[id]=el(id).checked;

 if(body.calendar==='caldav'){
   const selected=davCalendars.filter(c=>c.role);body.caldav_calendars=selected.length?selected:davCalendars.slice(0,1);
 }
 try{
  const saved=await serviceRequest(body);
  await readServices();
  if(saved.migration_error){
   el('service-status').textContent=saved.migration_error;
  }else{
   const n=(saved.queued_events||0)+(saved.queued_tasks||0);
   manageSaved(el('service-status'),n?'同步设置已生效 · '+n+' 项等待同步':'同步设置已生效');
  }
  if(serviceConfig.calendar==='outlook')await refreshOutlook();
  if(revision!==null)await load();
 }catch(e){el('service-status').textContent=e.message}finally{settingsBusy=false}
};
for(const [prefix,kind] of [['calendar','calendar'],['todo','todo']]){
 const choices=el('choices-'+prefix);
 el('find-'+prefix).onclick=async()=>{
  const trigger=el('find-'+prefix), version=serviceConfig?.version;
  const matchesSaved=()=>el(kind==='calendar'?'calendar':'reminder').value==='caldav'&&
    (kind==='calendar'?serviceConfig?.calendar:serviceConfig?.reminder)==='caldav'&&
    el(prefix+'_url').value.trim()===serviceConfig[prefix+'_url']&&el(prefix+'_user').value.trim()===serviceConfig[prefix+'_user']&&!el(prefix+'_password').value;
  if(!matchesSaved()){el('service-status').textContent='请先保存当前服务地址和账号，再查找集合。';return}
  trigger.disabled=true;el('service-status').textContent='设备正在查找可用集合。你可以继续填写设置。';
  try {
   let result=await serviceRequest({op:'discover',kind});
   if(result.discovery){
     const id=result.discovery,end=Date.now()+120000;
     do{
       await new Promise(r=>setTimeout(r,2000));
       if(location.hash!=='#sync'||document.hidden||version!==serviceConfig?.version)return;
       if(!matchesSaved())throw Error('账号信息已更改，保存后可以重新查找。');
       const res=await manageFetch('/api/agenda/settings?discovery='+id,{cache:'no-store'});
       result=await res.json();if(!res.ok||result.error)throw Error(result.error||'查找失败');
     }while(result.pending&&Date.now()<end);
     if(result.pending)throw Error('查找时间较长，可稍后再试或直接填写集合地址。');
   }
   if(kind==='calendar'){
     const rows=result.collections.map(c=>{
       const saved=davCalendars.find(v=>v.url===c.url);
       return {...c,role:saved?.role??0,destination:!!saved?.destination&&c.can_create!==false};
     });
     // Keep subscriptions that the directory did not list, including shared calendars.
     for(const c of davCalendars)if(c.role&&c.name!=='当前集合'&&!rows.some(r=>r.url===c.url))rows.push(c);
     if(rows.length)renderDavCalendars(rows);
     el('service-status').textContent=rows.length?'已找到 '+rows.length+' 个日历。选择用途和写入位置后保存。':'未找到可订阅的日历集合。';return;
   }
   choices.replaceChildren(new Option('选择集合',''));
   for(const c of result.collections)choices.add(new Option(c.name||c.url,c.url));
   choices.hidden=false;el('service-status').textContent=result.collections.length?'选择后保存即可使用':'服务未公布可用集合';
  }catch(e){el('service-status').textContent=e.message}finally{trigger.disabled=false}
 };
 if(choices)choices.onchange=()=>{if(choices.value)el(prefix+'_url').value=choices.value};
}
async function bind(disable){
 if(disable&&!confirm('停用官方待办同步？'))return;
 const msg=el('official-result');
 try{const r=await manageFetch('/api/official',{method:'POST',headers:{'Content-Type':'application/json'},
  body:JSON.stringify({device:el('official-device').value.trim(),key:disable?'':el('official-key').value.trim()})});
  const d=await r.json();if(!r.ok)throw Error(d.error);el('official-key').value='';if(disable)el('official-device').value='';await readServices();msg.textContent=disable?'已解除绑定':'已保存绑定';
 }catch(e){msg.textContent=e.message}
}
el('bind').onclick=()=>bind(false);el('unbind').onclick=()=>bind(true);
let outlookTimer=0,outlookSerial=0;
async function refreshOutlook(loadDirectory=false){
 const serial=++outlookSerial;clearTimeout(outlookTimer);outlookTimer=0;
 if(location.hash!=='#sync'||serviceConfig?.calendar!=='outlook')return;
 const r=await manageFetch('/api/outlook',{cache:'no-store'}),d=await r.json();
 if(serial!==outlookSerial||location.hash!=='#sync'||serviceConfig?.calendar!=='outlook')return;
 if(!r.ok)throw Error(d.error||'读取授权状态失败');
 el('outlook-client-field').hidden=el('outlook-save').hidden=!!d.configured;
 el('outlook-login').hidden=!d.configured||d.linked;el('outlook-login').disabled=!!d.active;
 el('outlook-forget').hidden=!d.configured||d.active;
 el('outlook-flow').hidden=!(d.active&&d.code&&d.url?.startsWith('https://'));
 el('outlook-code').textContent=d.code||'';el('outlook-link').href=d.url||'#';
 outlookLinked=!!d.linked;el('graph-subscription-panel').hidden=!outlookLinked;
 el('outlook-result').textContent=d.linked?'微软账号已连接':d.message||(d.configured?'应用已就绪，可开始授权。':'填写支持个人微软账号的 Entra 公共客户端应用 ID。');
 if(d.active)outlookTimer=setTimeout(()=>refreshOutlook(true).catch(e=>el('outlook-result').textContent=e.message),2500);
 else if(d.linked&&loadDirectory)await graphCalendar.open();
}
async function configureOutlook(op){
 if(op==='forget'&&!confirm('解除 Outlook 绑定并清除订阅？设备清单中的日程会保留。'))return;
 const msg=el('outlook-result'),button=el('outlook-'+(op==='client'?'save':op));button.disabled=true;
 try{
  const r=await manageFetch('/api/outlook',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({op,client_id:el('outlook-id').value.trim()})});
  const data=await r.json();if(!r.ok)throw Error(data.error);
  if(op==='forget'){el('outlook-id').value='';await readServices()}
  await refreshOutlook(true);
 }catch(e){msg.textContent=e.message}finally{if(!outlookTimer||op!=='login')button.disabled=false}
}
for(const [id,op] of [['save','client'],['login','login'],['forget','forget']])el('outlook-'+id).onclick=()=>configureOutlook(op);
let tab='tasks',allItems=[],foldCutoff=0,editSnapshot=null,graphKey='';
let revision=null, editId=0, editRevision=0, editDone=false, busy=false, draftChanged=false, offset=480;
const ZONES={'-720':'','-660':'','-600':'夏威夷','-570':'','-540':'阿拉斯加','-480':'洛杉矶 冬令','-420':'丹佛 冬令','-360':'芝加哥 冬令','-300':'纽约 冬令','-240':'纽约 夏令','-210':'','-180':'圣保罗','-120':'','-60':'','0':'伦敦 冬令','60':'巴黎 冬令','120':'巴黎 夏令','180':'莫斯科','210':'德黑兰','240':'迪拜','270':'喀布尔','300':'卡拉奇','330':'印度','345':'加德满都','360':'达卡','390':'仰光','420':'曼谷 雅加达','480':'北京 台北 新加坡','525':'','540':'东京 首尔','570':'阿德莱德','600':'悉尼 标准','630':'','660':'','720':'奥克兰 标准','765':'','780':'','840':''};
function zoneLabel(m){const a=Math.abs(m);return 'UTC'+(m<0?'-':'+')+String(Math.floor(a/60)).padStart(2,'0')+':'+String(a%60).padStart(2,'0')}
function localNow(){return new Date(Date.now()+offset*60000)}
function dateText(date){
  const s=String(date).padStart(8,'0');
  return s.slice(0,4)+'-'+s.slice(4,6)+'-'+s.slice(6);
}
function shiftDay(day,count){
 const v=dateText(day);const t=new Date(v+'T00:00:00Z');t.setUTCDate(t.getUTCDate()+count);
 return Number(t.toISOString().slice(0,10).replace(/-/g,''));
}
function timeText(minutes){
  return minutes<0?'':String(Math.floor(minutes/60)).padStart(2,'0')+':'+String(minutes%60).padStart(2,'0');
}
function updateInterval(){
  const active=el('interval').checked;
  const allDay=active && !el('time').value;
  el('end-clock').hidden=allDay;
  el('end-day-label').textContent=allDay?'最后一天（含）':'结束日期';
  el('ends').hidden=!active;
  el('time-label').textContent=active?'开始时间':'提醒时间（可选）';
  el('time').required=active && !allDay;
  el('end-date').required=active;
  el('end-time').required=active && !allDay;
  if(active&&!el('end-date').value)el('end-date').value=el('date').value;
}
function resetEditor(){
  draftChanged=false;editId=0;el('form-title').textContent=tab==='calendar'?'新建日程':'添加待办';el('title').value='';el('time').value='';
  el('kind').disabled=false;el('kind').value=tab==='calendar'?'calendar':'todo';
  el('date').value=tab==='calendar'?localNow().toISOString().slice(0,10):'';
  el('interval').checked=false;el('end-date').value='';el('end-time').value='';updateInterval();
  el('cancel').hidden=true;
}
function edit(item){
  if(busy || (draftChanged && !confirm('放弃当前草稿并编辑选中的待办？')))return;
  draftChanged=false;editSnapshot=item;editId=item.id;editDone=item.done;editRevision=revision;
  el('form-title').textContent='编辑事项';el('title').value=item.title;
  el('kind').value=item.source==='local'&&item.kind==='todo'?'local':item.kind;el('kind').disabled=true;
  el('date').value=item.undated?'':dateText(item.date);el('time').value=timeText(item.minutes);
  el('interval').checked=!!item.end_date;
  el('end-date').value=item.end_date?dateText(item.minutes<0?shiftDay(item.end_date,-1):item.end_date):'';
  el('end-time').value=item.end_date?timeText(item.end_minutes):'';updateInterval();
  el('cancel').hidden=false;el('title').focus();
}
const selection=new Map();
let batchMode='';
function updateBatch(){
  const items=[...selection.values()],n=items.length;
  const resend=items.filter(a=>a.op==='retry').length;
  const action={check:'标为完成',reopen:'改为未完成',remove:'删除',receipt:'提交核对结果'}[batchMode];
  el('batch-save').textContent=batchMode==='receipt'&&n?'关联 '+(n-resend)+' 项，重新发送 '+resend+' 项':(action||'处理')+'（'+n+'）';
  el('batch-save').disabled=!n||busy;
}
function batchAction(item){
  if(item.paused)return null;
  if(batchMode==='receipt'){
    if(!item.missing_receipt||!['极趣云','滴答清单'].includes(item.reminder_service))return null;
    return {op:item.receipt_candidates?.length?'attach_receipt':'retry',id:item.id};
  }
  if(item.state==='sending')return null;
  if(batchMode==='remove')return item.linked?null:{op:'remove',id:item.id};
  const done=batchMode==='check';
  return done===item.done?null:{op:'check',id:item.id,done};
}
function setBatch(mode){
  selection.clear();batchMode=mode;el('batch-bar').hidden=!mode;
  el('batch-toggle').textContent=mode?'退出批量':'批量处理';el('batch-toggle').setAttribute('aria-expanded',String(!!mode));
  el('batch-hint').textContent=mode==='receipt'?'已有副本请选择要关联的任务。仅在确认云端缺失后，才选中该项重新发送。':
    mode==='remove'?'提交后删除所选待办，已绑定的待办会同步删除云端原件。':'选择要更改完成状态的事项。';
  if(mode)el('batch-mode').value=mode;
  render(allItems,foldCutoff);updateBatch();
}
el('batch-toggle').onclick=()=>setBatch(batchMode?'':allItems.some(i=>i.missing_receipt)?'receipt':'check');
el('batch-mode').onchange=e=>setBatch(e.target.value);
el('batch-all').onclick=()=>{const boxes=[...el('items-panel').querySelectorAll('input.pick:not(:disabled)')].filter(x=>x.getClientRects().length);
  const select=boxes.some(x=>!x.checked);for(const box of boxes)if(box.checked!==select)box.click()};
el('batch-save').onclick=()=>{if(selection.size)mutate({op:'batch',items:[...selection.values()],revision})};
function render(tasks,cutoff){
  if(location.hash==='#calendar-local'&&serviceConfig?.calendar==='outlook')tasks=tasks.filter(item=>!item.linked||item.caldav||item.calendar_active===false);
  tasks=tasks.filter(item=>tab==='calendar'?((item.kind==='calendar'||item.has_calendar||item.linked)):(item.kind==='todo'||item.state==='sending'));
  const list=el('tasks');list.replaceChildren();
  const older=el('older'), history=el('history');older.replaceChildren();history.hidden=true;
  if(!tasks.length){list.textContent=tab==='calendar'?'当前没有日程。':'当前没有待办。';return}
  for(const item of tasks){
    const row=document.createElement('div');row.className=item.done?'task done':'task';
    const check=document.createElement('input');check.type='checkbox';check.checked=item.done;
    check.hidden=false;
    check.setAttribute('aria-label',item.title+' 完成状态');
    check.onchange=async()=>{const desired=check.checked;check.disabled=true;
      try{await mutate({op:'check',id:item.id,done:desired,revision},item)}
      finally{if(check.isConnected){check.checked=item.done;check.disabled=false}}};
    const body=document.createElement('div');body.className='item';
    const title=document.createElement('strong');title.textContent=item.title;
    const when=document.createElement('time');when.textContent=(item.undated?'':dateText(item.date)+(item.minutes>=0?' · '+timeText(item.minutes):' · 全天'));
    if(item.end_date && item.minutes<0){
      when.textContent+=' 至 '+dateText(shiftDay(item.end_date,-1));
    }else if(item.end_date){
      when.textContent+=' — '+(item.end_date===item.date?'':dateText(item.end_date)+' · ')+timeText(item.end_minutes);
    }
    if(item.overdue)when.textContent+=' · 已逾期';
    const meta=document.createElement('small');
    const cal=item.caldav?'CalDAV 日历':'Outlook',todo=item.reminder_service||'极趣云';
    meta.textContent=(when.textContent?' · ':'')+({local:'本机',official:todo,outlook:cal,both:cal+' · '+todo}[item.source])+
        ({queued:' · 已保存，等待'+[item.reminder_pending?todo:'',item.calendar_pending?cal:''].filter(Boolean).join('和')+'同步',sending:item.missing_receipt?' · 设备将自动匹配云端副本':' · 已收到云端编号，等待设备读回',deferred:' · 已完成，仅在本机保留',synced:'',local:''}[item.state]);
    body.append(title,when,meta);
    const change=document.createElement('button');change.textContent='编辑';change.onclick=()=>edit(item);
    const remove=document.createElement('button');remove.textContent=item.caldav&&item.linked&&item.kind==='todo'?'移除日历副本':'删除';
    remove.onclick=()=>{if(busy)return;
      if(remove.dataset.armed==='1'){mutate({op:'remove',id:item.id,revision});return}
      const label=remove.textContent;remove.dataset.armed='1';remove.textContent='确认'+label;
      remove.onblur=()=>{remove.dataset.armed='';remove.textContent=label};
    };
    row.append(check,body,change,remove);
    if(item.paused){meta.textContent+=' · 原服务已暂停';remove.disabled=true}
    if(item.linked && (item.calendar_active===false||item.calendar_editable===false)){
      change.textContent=item.calendar_active===false?'原日历未启用':'只读日程';change.disabled=true;remove.hidden=true;
    }else if(item.linked && !item.caldav) {
      change.textContent='打开日历';change.onclick=()=>{graphKey=item.calendar_key||'';location.hash='calendar'};remove.hidden=true;
    }
    if(item.can_mirror&&!batchMode){
      const link=document.createElement('button');link.textContent='加入日历';
      link.onclick=()=>mutate({op:'mirror',id:item.id,revision});row.append(link);
    }
    let copyPicker=null;
    if(item.state==='sending'){
      change.disabled=true;remove.disabled=true;
      if(item.missing_receipt && (todo==='滴答清单'||todo==='极趣云')){
        const matches=item.receipt_candidates||[];
        if(matches.length){
          copyPicker=document.createElement('select');copyPicker.setAttribute('aria-label','选择已有的滴答副本');
          if(matches.length>1)copyPicker.add(new Option('选择滴答任务 ID 尾号',''));
          for(const x of matches)copyPicker.add(new Option('滴答任务 · '+x.ref,x.id));
          const use=document.createElement('button');use.textContent='关联已有副本';use.disabled=!copyPicker.value;
          copyPicker.onchange=()=>{use.disabled=!copyPicker.value};
          use.onclick=()=>mutate({op:'attach_receipt',id:item.id,copy:Number(copyPicker.value),revision});
          meta.textContent+=' · '+matches.length+' 个可能的副本，关联后按本机记录补齐时间和完成状态';
          if(!batchMode||batchMode==='receipt')row.append(copyPicker);
          if(!batchMode)row.append(use);
        }else if(!batchMode){
          const retry=document.createElement('button');retry.textContent='已在'+todo+'核对无此项，重新发送';
          retry.onclick=()=>mutate({op:'retry',id:item.id,revision});row.append(retry);
        }
      }
    }
    if(batchMode){
      check.hidden=true;change.hidden=true;remove.hidden=true;
      const action=batchAction(item);
      if(action){
        const pick=document.createElement('input');pick.type='checkbox';pick.className='pick';pick.setAttribute('aria-label','选择 '+item.title);
        const prior=selection.get(item.id);
        if(copyPicker&&prior?.copy)copyPicker.value=String(prior.copy);
        pick.disabled=!!copyPicker&&!copyPicker.value;pick.checked=!pick.disabled&&!!prior;
        const select=()=>{
          if(pick.checked)selection.set(item.id,{...action,seen:revision,...(copyPicker?{copy:Number(copyPicker.value)}:{})});
          else selection.delete(item.id);
          updateBatch();
        };
        pick.onchange=select;
        if(copyPicker)copyPicker.onchange=()=>{pick.disabled=!copyPicker.value;pick.checked=!!copyPicker.value;select()};
        row.prepend(pick);
      }
    }
    const folded = item.state!=='sending' && item.done && item.completed_date > 0 && item.completed_date <= cutoff;
    (folded ? older : list).append(row);
  }
  history.hidden = older.childElementCount === 0;
  el('history-label').textContent='三天前及更早完成（'+older.childElementCount+'）';
}
async function load(){
  const res=await manageFetch('/api/tasks',{cache:'no-store',headers:{}});
  if(!res.ok){
    throw Error((await res.json()).error||'读取失败，请检查设备连接。');
  }
  const data=await res.json();revision=data.revision;
  if(data.utc_offset!==offset){offset=data.utc_offset;if(!editId&&!draftChanged)resetEditor()}
  el('sync-status').textContent=data.official_status;el('sync').hidden=false;checkPending=!!data.check_pending;
  el('board-minutes').value=data.board_minutes??30;
  if(!holdEdited)hold.value=data.notice_seconds??120;
  showClock(data.epoch);
  allItems=data.tasks;foldCutoff=data.fold_cutoff;render(allItems,foldCutoff);el('save').disabled=false;
  return data.tasks;
}
let queuedReceipt=null;
function deferReceipt(command,observed){
 const queued=queuedReceipt||{command,observed,route:location.hash,end:Date.now()+120000,delay:1500};
 queuedReceipt=queued;
 const later=()=>{
   if(queued!==queuedReceipt)return;
   if(document.hidden||location.hash!==queued.route||Date.now()>=queued.end){
     queuedReceipt=null;el('status').textContent='待办核对尚未提交，可稍后重试。';return;
   }
   if(busy){setTimeout(later,1000);return}
   mutate(command,observed,true);
 };
 setTimeout(later,queued.delay);queued.delay=Math.min(8000,queued.delay*2);
 el('status').textContent='云端核对中。这组操作将在本页自动重试，你可以继续编辑其他事项。';
}
async function mutate(command, observed, retrying=false){
  if(queuedReceipt&&!retrying){
    const ids=c=>(c.items||[c]).map(a=>a.id).filter(Boolean);
    if(ids(command).some(id=>ids(queuedReceipt.command).includes(id))||
       (command.items||[command]).some(a=>['retry','attach_receipt'].includes(a.op))){
      el('status').textContent='这组待办正在排队核对，可继续处理其他事项。';return;
    }
  }
  if(busy){el('status').textContent='正在保存上一项，请稍候';return}
  if(command.op!=='timezone' && revision===null)return;
  busy=true;el('status').textContent='正在提交…';
  const controls=['batch-toggle','batch-mode','batch-all','batch-save'];controls.forEach(id=>el(id).disabled=true);
  const writingDraft=command.op==='add'||command.op==='edit';
  const checks=[...el('items-panel').querySelectorAll('.task input,.task select')].map(control=>[control,control.disabled]);
  for(const [control] of checks)control.disabled=true;
  const fields=['title','date','time','interval','end-date','end-time','save','cancel'];
  if(writingDraft)fields.forEach(id=>el(id).disabled=true);
  try{
    const send=()=>manageFetch('/api/tasks',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(command)});
    let res=await send();
    if(res.status===423){deferReceipt(command,observed);return}
    if(retrying)queuedReceipt=null;
    if(command.op==='add'&&res.status===409){await load();command.revision=revision;res=await send()}

    if(res.status===409 && (observed||command.op==='edit')){
      const old=observed||editSnapshot;const fresh=(await load()).find(t=>t.id===command.id);
      if(old&&fresh){
        if(command.op==='check'&&fresh.done===command.done){manageSaved(el('status'),'完成状态已更新');return}
        const keys=command.op==='check'?['title','done','source','reminder_service','paused','linked']:['source','reminder_service','paused','title','date','minutes','end_date','end_minutes','done','undated','kind','linked'];
        if(command.revision!==revision && keys.every(k=>fresh[k]===old[k])){command.revision=revision;res=await send()}
      }
    }
    if(res.status===409){
      const reason=await res.json();
      if(command.op==='batch'&&reason.id)selection.delete(reason.id);
      const latest=await load();
      if(command.op==='batch'){
        const item=latest.find(t=>t.id===reason.id);updateBatch();
        throw Error((item?'「'+item.title+'」已变化，请重新选择。':'所选事项已变化，请核对选择。')+'本批未提交。');
      }
      if(command.op==='edit'){
        const item=latest.find(task=>task.id===editId);
        if(!item){
          if(el('kind').value==='calendar'){
            resetEditor();throw Error('这条草稿已离开待同步列表，请在日历编辑中核对。');
          }
          editId=0;el('kind').disabled=false;
          if(el('kind').value==='local')el('kind').value=tab==='calendar'?'calendar':'todo';
          el('form-title').textContent='另存为新事项';
          throw Error('原事项已删除，草稿已保留，可选择保存位置后另存。');
        }
        throw Error('这条事项已被修改，草稿已保留。重新打开该项可查看最新内容。');
      }
      throw Error(reason.error||'该事项已变化，请重新核对。');
    }
    if(!res.ok){const e=await res.json();throw Error(e.error||'保存失败')}
    if(command.op==='timezone'){el('status').textContent='时区已保存';setTimeout(reload,800);return}
    if(command.op==='add'||command.op==='edit'||(command.op==='remove' && command.id===editId))resetEditor();
    if(command.op==='batch')for(const a of command.items)selection.delete(a.id);
    await load();manageSaved(el('status'),command.op==='batch'?'已处理 '+command.items.length+' 项':command.op==='sync'?'已请求同步':command.op==='remove'?'事项已移除':'事项已保存到设备');
  }catch(err){if(retrying)queuedReceipt=null;el('status').textContent=err.message}
  finally{
    for(const [control,disabled] of checks)if(control.isConnected)control.disabled=disabled;
    if(writingDraft)fields.forEach(id=>el(id).disabled=false);
    controls.forEach(id=>el(id).disabled=false);busy=false;updateBatch();
  }
}
el('editor').onsubmit=event=>{
  event.preventDefault();const title=el('title').value.trim();
  if(!title || new TextEncoder().encode(title).length>120){
    el('status').textContent='事项须为 1–120 个 UTF-8 字节，约 40 个汉字。';return;
  }
  const civilDate=id=>Number(el(id).value.replaceAll('-',''));
  const minute=id=>{const t=el(id).value;return t?Number(t.slice(0,2))*60+Number(t.slice(3,5)):-1};
  const date=civilDate('date'), minutes=minute('time'), interval=el('interval').checked;
  const allDay=interval && minutes<0;
  const last=interval?civilDate('end-date'):0;
  const end_date=allDay&&last?shiftDay(last,1):last, end_minutes=allDay?0:interval?minute('end-time'):-1;
  if(interval&&(allDay ? end_date<=date : minutes<0||end_minutes<0||end_date<date||(end_date===date&&end_minutes<=minutes))){
    el('status').textContent='结束时间须晚于开始时间。跨天时请调整结束日期。';return;
  }
  const kind=el('kind').value;
  if(!date && (minutes>=0 || interval || kind==='calendar')){el('status').textContent='请先选择日期。';return}
  if(kind==='calendar' && minutes>=0 && !interval){el('status').textContent='定时日程需要起止时间。';return}
  mutate({kind,op:editId?'edit':'add',id:editId,title,date,minutes,end_date,end_minutes,done:editId?editDone:false,
          revision:editId?editRevision:revision});
};
el('editor').oninput=()=>{draftChanged=true};
el('interval').onchange=el('kind').onchange=el('time').oninput=updateInterval;
el('cancel').onclick=resetEditor;
async function reload(){
  if(busy)return;busy=true;
  try{await load();el('status').textContent=''}catch(err){el('status').textContent=err.message}
  finally{busy=false}
}
el('reload').onclick=reload;
el('new-item').onclick=()=>{resetEditor();el('title').focus()};
function showClock(epoch){
  el('zone').value=String(offset);
  el('clock-state').textContent=epoch?'设备时间 '+new Date((epoch+offset*60)*1000).toISOString().slice(0,16).replace('T',' ')+'（'+zoneLabel(offset)+'）':'设备尚未联网校时：请在设备设置中开启 Wi-Fi。';
}
for(const [m,place] of Object.entries(ZONES).sort((a,b)=>a[0]-b[0])){
  const option=document.createElement('option');option.value=m;
  option.textContent=zoneLabel(Number(m))+(place?'  '+place:'');el('zone').append(option);
}
el('zone').value=String(offset);
el('save-zone').onclick=()=>mutate({op:'timezone',utc_offset:Number(el('zone').value)});

function displaySetting(name,input,op,field,label){
 const button=el('save-'+name),msg=el(name+'-result');
 button.onclick=async()=>{
  button.disabled=input.disabled=true;
  try{const r=await manageFetch('/api/tasks',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({op,[field]:+input.value})});
   if(!r.ok)throw Error((await r.json()).error||label+'未保存');
   if(input===hold)holdEdited=false;
   manageSaved(msg,label+'已保存');
  }catch(e){msg.textContent=e.message}finally{button.disabled=input.disabled=false}
 };
}
displaySetting('board',el('board-minutes'),'board_interval','minutes','资讯轮播间隔');
displaySetting('notice',hold,'notice_hold','seconds','提醒屏停留时间');
let checkPending=false,watchTimer=0;
el('sync').onclick=async()=>{
  clearTimeout(watchTimer);
  await mutate({op:'sync'});
  const until=Date.now()+150000;
  const follow=async()=>{
    if(document.hidden||tab!=='tasks'||busy||editId||draftChanged)return;
    await reload();
    if(checkPending&&Date.now()<until)watchTimer=setTimeout(follow,4000);
  };
  watchTimer=setTimeout(follow,1800);
};
async function showTab(){
 if(batchMode)setBatch('');
 const route=location.hash.slice(1);tab=route==='calendar-local'?'calendar':['calendar','sync'].includes(route)?route:'tasks';
 document.querySelectorAll('.tabs a').forEach(a=>{if(a.hash==='#'+tab)a.setAttribute('aria-current','page');else a.removeAttribute('aria-current')});
 el('sync-panel').hidden=tab!=='sync';const graph=tab==='calendar'&&route!=='calendar-local'&&serviceConfig?.calendar==='outlook';
 el('calendar-view-link').hidden=!graph||!allItems.some(i=>i.kind==='calendar'&&(!i.linked||i.caldav||i.calendar_active===false));
 el('items-panel').hidden=tab==='sync'||graph;el('graph-panel').hidden=!graph;
 el('status').textContent='';el('list-title').textContent=tab==='calendar'?'日程列表':'待办列表';
 resetEditor();render(allItems,foldCutoff);
 try{if(graph){const key=graphKey;graphKey='';await graphCalendar.open(key)}
     else if(tab==='sync'){await readServices();if(serviceConfig.calendar==='outlook')await refreshOutlook(true)}
     else await load()}
 catch(e){el('status').textContent=e.message}
}
async function startAgenda(){
 try{await readServices();await load();await showTab();window.addEventListener('hashchange',showTab)}
 catch(e){el('status').textContent=e.message}
}
</script>)PLANNER"
