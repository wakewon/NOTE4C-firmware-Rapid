R"OUTLOOK(<!doctype html>
<html lang="zh-Hans"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Outlook 日历 · 日程簿</title><style>
[hidden]{display:none!important}*{box-sizing:border-box}body{margin:0;background:#f5f2ea;color:#241f1b;font:16px/1.5 system-ui,sans-serif}
main{max-width:760px;margin:auto;padding:20px}header,.bar,.buttons{display:flex;align-items:center;justify-content:space-between;gap:10px}
header{border-bottom:3px solid}h1,h2{font-family:"Songti SC",serif}h1{font-size:28px}h2{font-size:20px}a{color:inherit}
form{margin:20px 0}details{border-block:1px solid #b7b0a4;padding:12px 0}
summary{cursor:pointer;font-weight:bold}#sources label{display:flex;align-items:center;justify-content:space-between;gap:8px}
select{max-width:100%}.event{display:grid;gap:3px}.event .buttons button{font-size:14px}
.event.done strong{text-decoration:line-through}#coverage{display:block;margin-top:10px}button:disabled{opacity:.55}
select,input,button{font:inherit;padding:7px;border:1px solid #a99f90;border-radius:3px}button{background:#fffdf8;cursor:pointer}
.primary{color:white;background:#9d2923}label{display:block;margin-bottom:7px}input:not([type=checkbox]){width:100%}
.dates{display:grid;grid-template-columns:1fr 1fr;gap:8px}.event{padding:9px 0;border-bottom:1px solid #cec7bb}.event strong{overflow-wrap:anywhere}
small{color:#5c584f}.buttons{justify-content:flex-start;flex-wrap:wrap}#msg{min-height:1.6em;color:#852820}
</style><main><header><h1>Outlook 日历</h1><a href="/planner">日程待办</a></header>
<form id="unlock"><label>设备屏幕上的网页编辑码<input id="pin" inputmode="numeric" maxlength="8" required autocomplete="off"></label>
<button class="primary">打开日历</button></form><p id="msg" role="status"></p>
<section id="content" hidden><details><summary>订阅日历与同步范围</summary><form id="subscriptions">
<label>从今天起同步未来 <select id="months" aria-label="同步月数"></select></label>
<div id="sources"></div><button class="primary">保存订阅并同步</button> <button type="submit" name="reset">恢复默认订阅</button><small id="coverage"></small></form></details>
<form id="edit"><h2 id="heading">新建日程</h2><label id="destination">保存到 <select id="calendar" required></select></label>
<label>标题<input id="title" maxlength="120" required></label><label><input id="all" type="checkbox"> 全天</label>
<div class="dates"><label>开始日期<input id="start" type="date" required></label><label><span id="end-label">结束日期</span><input id="end" type="date" required></label>
<label class="timed">开始时间<input id="m" type="time"></label><label class="timed">结束时间<input id="n" type="time"></label></div>
<div class="buttons"><button class="primary" id="save">保存到 Outlook</button><button type="button" id="cancel">清空</button></div></form>
<div class="bar"><h2>已同步日程</h2><button id="reload">从 Outlook 刷新</button></div><p id="zone"></p><div id="events"></div>
<details id="history" hidden><summary id="history-label"></summary><div id="older"></div></details></section></main>
<script>
'use strict';
const $=id=>document.getElementById(id), url='/api/outlook/events';
let pin='',offset=0,selected=null,writing=false,retryBody=null;
for(let i=1;i<=12;i++) $('months').add(new Option(i+' 个月',i));
function subscriptions(d){
 const prefs=d.subscriptions, sources=$('sources'), target=$('calendar'), previous=target.value;
 sources.replaceChildren();target.replaceChildren();$('months').value=prefs.months;
 for(const s of prefs.sources){
  const label=document.createElement('label'), role=document.createElement('select');
  label.textContent=s.name+(s.writable?'':'（只读）');role.dataset.id=s.id;
  role.add(new Option('不订阅',0));role.add(new Option('可勾选日程',1));role.add(new Option('节日、生日与纪念日',3));role.add(new Option('同步到官方待办',4));
  role.value=s.role;label.append(role);sources.append(label);
  if(s.role && s.writable)target.add(new Option(s.name,s.id,false,s.primary));
 }
 if([...target.options].some(o=>o.value===previous))target.value=previous;
 if(!prefs.sources.length)sources.textContent='请先从 Outlook 刷新日历目录。';
 const flags=d.publicCoverage, fallback=d.publicBundled?'使用内置年表':'待下载';
 $('coverage').textContent=d.publicYear+' 年 · 农历与节气'+(flags&1?'已在线更新':fallback)+' · 中国放假与补班'+(flags&2?'已在线更新':fallback);
}
function saveState(){$('save').disabled=writing||(!selected&&!$('calendar').value)}
$('subscriptions').onsubmit=ev=>{ev.preventDefault();submit({op:'subscriptions',months:Number($('months').value),reset:ev.submitter?.name==='reset',
 sources:[...document.querySelectorAll('#sources select')].map(s=>({id:s.dataset.id,role:Number(s.value)}))})};
async function api(path,body){
 const headers={'X-Calendar-Pin':pin}, opts={headers,cache:'no-store'};
 if(body){opts.method='POST';headers['Content-Type']='application/json';opts.body=JSON.stringify(body)}
 const r=await fetch(path,opts),data=await r.json();if(!r.ok)throw Error(data.error||'设备请求失败');return data;
}
function iso(d){const v=String(d);return v.slice(0,4)+'-'+v.slice(4,6)+'-'+v.slice(6,8)}
function stamp(d,m,add=0){return new Date(Date.parse(iso(d)+'T00:00:00Z')+(m+add)*60000).toISOString()}
const dateNum=v=>Number(v.replaceAll('-',''));
function minutes(v){return v?Number(v.slice(0,2))*60+Number(v.slice(3,5)):-1}
function local(e){
 const s=stamp(e.start,e.m,e.type?0:offset), t=stamp(e.end,e.n,e.type?-1440:offset);
 return {start:s.slice(0,10),end:t.slice(0,10),m:s.slice(11,16),n:t.slice(11,16)};
}
function times(){document.querySelectorAll('.timed').forEach(l=>l.hidden=$('all').checked);
 $('m').required=$('n').required=!$('all').checked;$('end-label').textContent=$('all').checked?'最后一天（含）':'结束日期'}
function fill(e){
 selected=e;retryBody=null;const today=new Date(Date.now()+offset*60000).toISOString().slice(0,10);
 const v=e?local(e):{start:today,end:today,m:'09:00',n:'10:00'};
 for(const key of ['start','end','m','n'])$(key).value=v[key];
 $('all').checked=!!e?.type;$('title').value=e?.title||'';$('heading').textContent=e?'编辑日程':'新建日程';$('destination').hidden=!!e;$('calendar').disabled=!!e;times();saveState();
}
function button(label,act){const b=document.createElement('button');b.type='button';b.textContent=label;b.onclick=act;return b}
async function load(){
 const d=await api(url);subscriptions(d);offset=d.offset;$('zone').textContent='设备时区 UTC'+(offset>=0?'+':'−')+Math.floor(Math.abs(offset)/60)+':'+String(Math.abs(offset)%60).padStart(2,'0');
 const list=$('events');list.replaceChildren();
  const older=$('older'), history=$('history');older.replaceChildren();history.hidden=true;
 for(const e of d.events.sort((a,b)=>a.start-b.start||a.m-b.m)){
  const row=document.createElement('div'),title=document.createElement('strong'),meta=document.createElement('small');
  row.className=e.done?'event done':'event';title.textContent=e.title;const v=local(e);
  meta.textContent=[v.start,e.type?'全天':v.m,'至',v.end,e.type?'':v.n,e.type===2?'节假日':''].join(' ');
  row.append(title,meta);
  if(!e.reference && e.type!==2)row.append(button(e.done?'撤销完成':'标记完成',async()=>{
    if(writing)return;writing=true;
    try{await api('/api/tasks',{op:'event_check',key:e.id,done:!e.done,revision:d.planner_revision});await load();$('msg').textContent='完成状态已保存'}
    catch(err){$('msg').textContent=err.message}finally{writing=false}
  }));
  if(e.etag){const controls=document.createElement('div');controls.className='buttons';
   controls.append(button('编辑',()=>{if(!writing){fill(e);$('title').focus()}}),button('删除',()=>{if(!writing&&confirm('从 Outlook 删除「'+e.title+'」？'))submit({op:'delete',id:e.id,etag:e.etag})}));row.append(controls)}
  const folded = e.done && e.completed_date > 0 && e.completed_date <= d.fold_cutoff;
    (folded ? older : list).append(row);
 }
  history.hidden = older.childElementCount === 0;
  $('history-label').textContent='三天前及更早完成（'+older.childElementCount+'）';
 if(!d.events.length)list.textContent='当前同步范围内没有日程。';
 if(!d.linked)throw Error('请先在设备上登录微软账号。');
}
function job(){return Array.from(crypto.getRandomValues(new Uint8Array(16)),n=>n.toString(16).padStart(2,'0')).join('')}
async function submit(fields){
 if(writing)return;
 const signature=JSON.stringify(fields);
 if(!retryBody||retryBody.signature!==signature)retryBody={signature,data:{...fields,job:job()}};
 const body=retryBody.data;writing=true;$('save').disabled=true;$('msg').textContent=['sync','subscriptions'].includes(fields.op)?'正在同步日历…':'正在写入 Outlook…';
 try{
  await api(url,body);
  for(let i=0;i<170;i++){
   await new Promise(r=>setTimeout(r,1500));
   const s=await api(url+'?status=1');
   if(s.job!==body.job)throw Error('设备会话已更新，请重读缓存核对结果。');
   if(s.result==='pending')continue;
   if(s.result!=='saved')throw Error(s.message||'写入失败');
   await load();if(fields.op!=='sync')fill(null);else retryBody=null;
   $('msg').textContent=!['sync','subscriptions'].includes(fields.op)&&s.message.startsWith('已同步')?'Outlook 已保存，设备已同步。':s.message;return;
  }
  throw Error('仍在等待设备，请稍后核对结果。');
 }catch(e){$('msg').textContent=e.message}finally{writing=false;saveState()}
}
$('unlock').onsubmit=async ev=>{ev.preventDefault();pin=$('pin').value.trim();
 try{await load();$('unlock').hidden=true;$('content').hidden=false;$('msg').textContent='';fill(null)}catch(e){$('msg').textContent=e.message}};
$('edit').onsubmit=ev=>{ev.preventDefault();
 const all=$('all').checked, title=$('title').value.trim(), ed=dateNum($('end').value);
 if(!title||new TextEncoder().encode(title).length>120){$('msg').textContent='标题限 1–120 个 UTF-8 字节';return}
 const fields={op:selected?'update':'create',id:selected?.id||'',etag:selected?.etag||'',title,
  start:dateNum($('start').value),m:all?0:minutes($('m').value),end:all?dateNum(stamp(ed,0,1440).slice(0,10)):ed,
  n:all?0:minutes($('n').value),type:all?1:0,offset};
 if(!selected)fields.calendar=$('calendar').value;
 submit(fields);
};
$('all').onchange=times;$('cancel').onclick=()=>{if(!writing)fill(null)};
$('reload').onclick=()=>submit({op:'sync'});
</script></html>)OUTLOOK"
