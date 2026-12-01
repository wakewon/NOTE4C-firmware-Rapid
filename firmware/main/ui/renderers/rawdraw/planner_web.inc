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
select,input:not([type=checkbox]){width:100%;max-width:100%;margin-top:4px;min-height:42px;padding:7px 9px;border:1px solid #a99f90;border-radius:3px;background:white}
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
.tabs{display:flex;gap:4px;border-bottom:1px solid #aaa799;padding:0 0 8px;flex-wrap:wrap}.tabs a{padding:8px 16px;text-decoration:none;border-radius:3px;font-weight:650}.tabs a[aria-current]{background:var(--ink);color:white}
.workspace{display:grid;grid-template-columns:minmax(0,1.2fr) minmax(260px,.8fr);gap:26px;align-items:start}.records{grid-column:1;grid-row:1}.item-form{grid-column:2;grid-row:1;margin:0}.summary,.bar,.buttons{display:flex;gap:10px;align-items:center;justify-content:space-between}.buttons{justify-content:flex-start;flex-wrap:wrap}.event,.task{padding:14px 0;border-bottom:1px solid #d8d4c8}.event{display:grid;gap:6px}button{min-height:38px}.task input{flex:none;width:23px;height:23px;cursor:pointer}.task{flex-wrap:wrap}.item{min-width:120px}fieldset{border:0;padding:0;min-width:0}.advanced,#graph-subscription-panel{margin:14px 0;border-top:1px solid #d2cabd;padding-top:12px}summary{cursor:pointer;font-weight:600}
#sync-panel{max-width:720px}#sync-panel form{margin-top:10px}#status:empty{min-height:0;margin:14px 0}#graph-sources select{max-width:100%}input[type=checkbox]{accent-color:var(--accent)}
@media(max-width:680px){main{padding:12px 14px 32px}.tabs a{padding:8px 12px}.workspace{display:flex;flex-direction:column;gap:18px}.workspace>*{width:100%}.records{order:1}.item-form{order:2}.task button{min-height:40px}.dates label{min-width:118px}}
)PLANNER"
#include "management_nav_css.inc"
R"PLANNER(</style></head><body><main>
<header class="manage-header"><a class="manage-home" href="/">设备管理</a><h1>日程管理</h1></header>
<nav class="tabs" aria-label="日程管理"><a href="#tasks">待办编辑</a><a href="#calendar">日历编辑</a><a href="#sync">同步设置</a></nav>
<p id="status" role="status" aria-live="polite"></p>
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
<section class="records"><div class="summary"><h2 id="list-title">待办列表</h2><div><button type="button" id="new-item">新建</button> <button id="reload">刷新</button></div></div>
<p><small id="sync-status"></small> <button id="sync" hidden>立即同步</button></p>
<div id="tasks"></div>
<details id="history" hidden><summary id="history-label"></summary><div id="older"></div></details>
</section></section><section id="sync-panel" hidden><h2>同步服务</h2>
<form id="service-form"><fieldset disabled id="service-fields">
<label>日历服务<select id="calendar"><option value="outlook">Outlook</option><option value="caldav">CalDAV 日历</option></select></label>
<div id="dav-event-fields"><label>日历集合地址<input id="calendar_url" type="url" placeholder="https://…/calendar/"></label>
<label>日历账号<input id="calendar_user" autocomplete="off"></label><label>日历专用密码<input id="calendar_password" type="password" autocomplete="new-password"></label>
<button type="button" id="find-calendar">查找日历集合</button><select aria-label="可用日历集合" id="choices-calendar" hidden></select></div>
<label>待办服务<select id="reminder"><option value="official">极趣云官方待办</option><option value="caldav">CalDAV 待办</option><option value="dida">滴答清单</option></select></label>
<div id="dav-todo-fields"><label>待办集合地址<input id="todo_url" type="url" placeholder="https://…/tasks/"></label>
<label>待办账号<input id="todo_user" autocomplete="off"></label><label>待办专用密码<input id="todo_password" type="password" autocomplete="new-password"></label>
<button type="button" id="find-todo">查找待办集合</button><select aria-label="可用待办集合" id="choices-todo" hidden></select></div>
<div id="dida-fields"><label>滴答清单项目 ID<input id="project" autocomplete="off" aria-describedby="project-help" autocapitalize="none" spellcheck="false"></label><small id="project-help">填写普通清单的项目 ID。暂不支持收集箱（inbox）。</small><label>滴答 API Token<input id="token" type="password" autocomplete="new-password"></label></div>
<p><small id="credential-help">密码和令牌留空可沿用已保存的凭据。</small></p>
<label><input type="checkbox" id="mirror"> 将有起止时间的待办同时写入日历</label>
<details class="advanced"><summary>高级设置 · 已完成事项清理</summary>
<label>待办保留期限<select id="reminder_days"></select></label><label id="reminder_days-field" hidden>待办保留天数<input id="reminder_days-custom" type="number" min="1" max="3650" step="1" value="30" disabled></label><label><input id="delete_tasks" type="checkbox"> 到期同步删除云端待办</label>
<label>日程保留期限<select id="calendar_days"></select></label><label id="calendar_days-field" hidden>日程保留天数<input id="calendar_days-custom" type="number" min="1" max="3650" step="1" value="30" disabled></label><label><input id="delete_events" type="checkbox"> 到期同步删除云端日程</label>
<small>默认仅清理设备。关联两个服务的事项，只有两边期限均届满并均允许删除时才处理云端。版本冲突、邀请或重复日程优先保留。</small>
</details><details class="advanced"><summary>迁移设备上的旧事项</summary>
<p><small>选择本次要复制到所选服务的内容。已有副本会跳过。</small></p>
<label><input type="checkbox" id="copy_old_events" autocomplete="off"> 将旧日程复制到所选日历</label>
<label><input type="checkbox" id="copy_old_tasks" autocomplete="off"> 将旧待办复制到所选待办账号</label>
</details><div class="actions"><button class="primary">保存同步设置</button></div>
</fieldset></form><p id="service-status" role="status"></p><details id="graph-subscription-panel"><summary>Outlook 高级设置 · 订阅与同步范围</summary><form id="graph-subscriptions">
<label>从今天起同步未来 <select id="graph-months" aria-label="同步月数"></select></label>
<div id="graph-sources"></div><button class="primary">保存订阅并同步</button> <button type="submit" name="reset">恢复默认订阅</button><small id="graph-coverage"></small></form></details>
<footer><h2>时间与时区</h2><p id="clock-state">正在读取设备时间…</p>
<label>时区<select id="zone"></select></label>
<div class="actions"><button id="save-zone" type="button">保存时区</button></div>
<small>设备联网后自动校准时间，无需手动设置。时区为固定偏移，不随夏令时切换。</small></footer>
<details class="advanced" id="official-advanced"><summary>极趣云高级设置 · 绑定账号</summary><p>填写极趣云 API Key 和该账号名下的设备 ID。</p>
<label>设备 ID<input id="official-device" autocomplete="off" placeholder="AA:BB:CC:DD:EE:FF" maxlength="17"></label>
<label>API Key<input id="official-key" type="password" autocomplete="off" maxlength="512"></label>
<div class="actions"><button id="bind">保存绑定</button><button id="unbind">停用同步</button></div><p id="official-result" role="status"></p></details>
<details class="advanced" id="outlook-advanced"><summary>Outlook 高级设置 · 账号授权</summary><p>保存 Microsoft Entra 应用 ID 后，在设备「设置 → 日程 → 日历同步」登录。</p>
<label>公共客户端应用 ID<input id="outlook-id" placeholder="xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" maxlength="36"></label>
<div class="actions"><button id="outlook-save">保存应用 ID</button><button id="outlook-forget">解除绑定</button></div>
<p id="outlook-result" role="status"></p></details>
</section><script>
'use strict';
const el=id=>document.getElementById(id);
let serviceConfig=null,settingsBusy=false;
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
 el('dav-event-fields').hidden=el('calendar').value!=='caldav';el('dav-todo-fields').hidden=el('reminder').value!=='caldav';
 el('dida-fields').hidden=el('reminder').value!=='dida';
 el('outlook-advanced').hidden=el('calendar').value!=='outlook';
 el('official-advanced').hidden=el('reminder').value!=='official';
 el('graph-subscription-panel').hidden=el('calendar').value!=='outlook'||serviceConfig?.calendar!=='outlook';
}
el('calendar').onchange=el('reminder').onchange=showServices;
async function serviceRequest(body){
 const headers={};
 if(body){headers['Content-Type']='application/json';}
 const r=await manageFetch('/api/agenda/settings',{cache:'no-store',method:body?'POST':'GET',headers,body:body?JSON.stringify(body):undefined});
 const d=await r.json();if(!r.ok)throw Error(d.error||'读取同步设置失败');return d;
}
async function readServices(){
 serviceConfig=await serviceRequest();const d=serviceConfig;
 for(const id of ['copy_old_tasks','copy_old_events'])el(id).checked=false;
 for(const id of ['calendar','reminder','reminder_days','calendar_days',...credentialIds]){
  el(id).value=secretIds.includes(id)?'':d[id]??'';
  if(id==='reminder_days'||id==='calendar_days'){
   if(el(id).selectedIndex<0){el(id).value='custom';el(id+'-custom').value=d[id];}
   el(id).onchange();
  }

 }
 for(const id of ['mirror','delete_tasks','delete_events'])el(id).checked=d[id];
 for(const id of secretIds)el(id).placeholder=d[id+'_set']?'已保存，留空沿用':'';

 el('service-fields').disabled=false;showServices();
}

el('service-form').onsubmit=async e=>{
 e.preventDefault();if(!serviceConfig||settingsBusy)return;settingsBusy=true;
 const body={version:serviceConfig.version};
 for(const id of ['calendar','reminder',...credentialIds])body[id]=el(id).value.trim();
 for(const id of ['reminder_days','calendar_days'])body[id]=Number(el(id).value==='custom'?el(id+'-custom').value:el(id).value);
 for(const id of ['mirror','delete_tasks','delete_events'])body[id]=el(id).checked;
 for(const id of ['copy_old_tasks','copy_old_events'])body[id]=el(id).checked;
 if(body.copy_old_tasks)body.official_list=serviceConfig.official_list;
 try{
  const saved=await serviceRequest(body);
  await readServices();
  if(saved.migration_error){
   el('service-status').textContent=saved.migration_error+'。处理后可重新勾选并保存。';
  }else{
   const counts=[];
   if(body.copy_old_events)counts.push('日程 '+saved.queued_events+' 项');
   if(body.copy_old_tasks)counts.push('待办 '+saved.queued_tasks+' 项');
   el('service-status').textContent=counts.length?'已保存，本次加入同步：'+counts.join('、'):'已保存';
  }
  if(revision!==null)await load();
 }catch(e){el('service-status').textContent=e.message}finally{settingsBusy=false}
};
for(const [prefix,kind] of [['calendar','calendar'],['todo','todo']]){
 const choices=el('choices-'+prefix);
 el('find-'+prefix).onclick=async()=>{
  if(settingsBusy)return;settingsBusy=true;el('service-status').textContent='正在查找集合…';
  try {
   const result=await serviceRequest({op:'discover',kind});
   choices.replaceChildren(new Option('选择集合',''));
   for(const c of result.collections)choices.add(new Option(c.name||c.url,c.url));
   choices.hidden=false;el('service-status').textContent=result.collections.length?'选择后保存即可使用':'服务未公布可用集合';
  }catch(e){el('service-status').textContent=e.message}finally{settingsBusy=false}
 };
 choices.onchange=()=>{if(choices.value)el(prefix+'_url').value=choices.value};
}
async function bind(disable){
 if(disable&&!confirm('停用官方待办同步？'))return;
 const msg=el('official-result');
 try{const r=await manageFetch('/api/official',{method:'POST',headers:{'Content-Type':'application/json'},
  body:JSON.stringify({device:el('official-device').value.trim(),key:disable?'':el('official-key').value.trim()})});
  const d=await r.json();if(!r.ok)throw Error(d.error);el('official-key').value='';msg.textContent=disable?'已停用':'已保存绑定';
 }catch(e){msg.textContent=e.message}
}
el('bind').onclick=()=>bind(false);el('unbind').onclick=()=>bind(true);
async function configureOutlook(op){
  if(op==='forget'&&!confirm('解除本机的 Outlook 绑定并清除已下载的日历？'))return;
  const msg=el('outlook-result');
  try{
    const r=await manageFetch('/api/outlook',{method:'POST',headers:{'Content-Type':'application/json'},
      body:JSON.stringify({op,client_id:el('outlook-id').value.trim()})});
    const data=await r.json();if(!r.ok)throw Error(data.error);
    msg.textContent=op==='forget'?'已解除绑定':'已保存。请在设备日程设置中登录。';
  }catch(e){msg.textContent=e.message}
}
el('outlook-save').onclick=()=>configureOutlook('client');
el('outlook-forget').onclick=()=>configureOutlook('forget');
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
  el('kind').value=item.source==='local'?'local':item.kind;el('kind').disabled=true;
  el('date').value=item.undated?'':dateText(item.date);el('time').value=timeText(item.minutes);
  el('interval').checked=!!item.end_date;
  el('end-date').value=item.end_date?dateText(item.minutes<0?shiftDay(item.end_date,-1):item.end_date):'';
  el('end-time').value=item.end_date?timeText(item.end_minutes):'';updateInterval();
  el('cancel').hidden=false;el('title').focus();
}
function render(tasks,cutoff){
  tasks=tasks.filter(item=>tab==='calendar'?(item.calendar_active!==false&&(item.kind==='calendar'||item.has_calendar||item.linked)):item.kind==='todo');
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
    const meta=document.createElement('small');
    const cal=item.caldav?'CalDAV 日历':'Outlook',todo=item.reminder_service||'极趣云';
    meta.textContent=(when.textContent?' · ':'')+({local:'本机',official:todo,outlook:cal,both:cal+' · '+todo}[item.source])+
        ({queued:' · 待同步',sending:' · 等待云端确认',synced:'',local:''}[item.state]);
    body.append(title,when,meta);
    const change=document.createElement('button');change.textContent='编辑';change.onclick=()=>edit(item);
    const remove=document.createElement('button');remove.textContent=item.caldav&&item.linked&&item.kind==='todo'?'移除日历副本':'删除';
    remove.onclick=()=>{if(!busy && confirm(remove.textContent+'「'+item.title+'」？'))mutate({op:'remove',id:item.id,revision})};
    row.append(check,body,change,remove);
    if(item.linked && (item.calendar_active===false||item.calendar_editable===false)){
      change.textContent=item.calendar_active===false?'原日历未启用':'只读日程';change.disabled=true;remove.hidden=true;
    }else if(item.linked && !item.caldav) {
      change.textContent='打开日历';change.onclick=()=>{graphKey=item.calendar_key||'';location.hash='calendar'};remove.hidden=true;
    }
    if(item.can_mirror){
      const link=document.createElement('button');link.textContent='加入日历';
      link.onclick=()=>mutate({op:'mirror',id:item.id,revision});row.append(link);
    }
    if(item.state==='sending'){
      change.disabled=true;remove.disabled=true;
      if(item.source==='official'||item.source==='both'){
        const retry=document.createElement('button');retry.textContent='核对后重试';
        retry.onclick=()=>{if(confirm('已在当前待办服务中核对，并确认创建未成功？'))mutate({op:'retry',id:item.id,revision})};
        row.append(retry);
      }
    }
    const folded = item.done && item.completed_date > 0 && item.completed_date <= cutoff;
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
  el('sync-status').textContent=data.official_status;el('sync').hidden=false;
  showClock(data.epoch);
  allItems=data.tasks;foldCutoff=data.fold_cutoff;render(allItems,foldCutoff);el('save').disabled=false;
  return data.tasks;
}
async function mutate(command, observed){
  if(busy){el('status').textContent='正在保存上一项，请稍候';return}
  if(command.op!=='timezone' && revision===null)return;
  busy=true;el('status').textContent='正在提交…';
  const writingDraft=command.op==='add'||command.op==='edit';
  const checks=[...el('items-panel').querySelectorAll('.task input[type=checkbox]')];checks.forEach(c=>c.disabled=true);
  const fields=['title','date','time','interval','end-date','end-time','save','cancel'];
  if(writingDraft)fields.forEach(id=>el(id).disabled=true);
  try{
    const send=()=>manageFetch('/api/tasks',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(command)});
    let res=await send();
    if(res.status===409 && (observed||command.op==='edit')){
      const old=observed||editSnapshot;const fresh=(await load()).find(t=>t.id===command.id);
      if(old&&fresh){
        if(command.op==='check'&&fresh.done===command.done){el('status').textContent='完成状态已保存';return}
        const keys=command.op==='check'?['title','done']:['title','date','minutes','end_date','end_minutes','done','undated','kind','linked'];
        if(command.revision!==revision && keys.every(k=>fresh[k]===old[k])){command.revision=revision;res=await send()}
      }
    }
    if(res.status===409){
      const latest=await load();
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
        editRevision=revision;editDone=item.done;
      }
      throw Error('列表已有更改，请核对最新内容后再提交。');
    }
    if(!res.ok){const e=await res.json();throw Error(e.error||'保存失败')}
    if(command.op==='timezone'){el('status').textContent='时区已保存';setTimeout(reload,800);return}
    if(command.op==='add'||command.op==='edit'||(command.op==='remove' && command.id===editId))resetEditor();
    await load();el('status').textContent=command.op==='sync'?'已请求同步，请稍后刷新查看结果。':'已保存到设备';
  }catch(err){el('status').textContent=err.message}
  finally{
    checks.forEach(c=>c.disabled=false);
    if(writingDraft)fields.forEach(id=>el(id).disabled=false);
    busy=false;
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

el('sync').onclick=()=>mutate({op:'sync'});
async function showTab(){
 const route=location.hash.slice(1);tab=['calendar','sync'].includes(route)?route:'tasks';
 document.querySelectorAll('.tabs a').forEach(a=>{if(a.hash==='#'+tab)a.setAttribute('aria-current','page');else a.removeAttribute('aria-current')});
 el('sync-panel').hidden=tab!=='sync';const graph=tab==='calendar'&&serviceConfig?.calendar==='outlook';
 el('items-panel').hidden=tab==='sync'||graph;el('graph-panel').hidden=!graph;
 el('status').textContent='';el('list-title').textContent=tab==='calendar'?'日程列表':'待办列表';
 resetEditor();render(allItems,foldCutoff);
 try{if(graph){const key=graphKey;graphKey='';await graphCalendar.open(key)}
     else if(tab==='sync'){await readServices();if(serviceConfig.calendar==='outlook')await graphCalendar.open()}
     else await load()}
 catch(e){el('status').textContent=e.message}
}
async function startAgenda(){
 try{await readServices();await load();await showTab();window.addEventListener('hashchange',showTab)}
 catch(e){el('status').textContent=e.message}
}
</script>)PLANNER"
