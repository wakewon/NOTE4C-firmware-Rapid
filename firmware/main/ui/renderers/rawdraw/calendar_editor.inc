R"GRAPH(<section id="graph-panel" class="workspace" hidden><form id="graph-edit" class="item-form"><h2 id="graph-heading">新建日程</h2><label id="graph-destination">保存到 <select id="graph-calendar" required></select></label>
<label>标题<input id="graph-title" maxlength="120" required></label><label><input id="graph-all" type="checkbox"> 全天</label>
<div class="dates"><label>开始日期<input id="graph-start" type="date" required></label><label><span id="graph-end-label">结束日期</span><input id="graph-end" type="date" required></label>
<label class="timed">开始时间<input id="graph-m" type="time"></label><label class="timed">结束时间<input id="graph-n" type="time"></label></div>
<div class="actions"><button class="primary" id="graph-save">保存日程</button><button type="button" id="graph-cancel">清空</button></div></form>
<section class="records"><div class="bar"><h2>日程列表</h2><div class="buttons"><button id="graph-new" type="button">新建</button> <button id="graph-reload">刷新</button></div></div><p id="graph-zone"></p><div id="graph-jobs" hidden></div><div id="graph-events"></div>
<details id="graph-history" hidden><summary id="graph-history-label"></summary><div id="graph-older"></div></details></section></section><script>
const graphCalendar=(()=>{
'use strict';
const $=id=>document.getElementById('graph-'+id), url='/api/outlook/events';
let lastEvents=[],offset=0,selected=null,writing=false,retryBody=null;
for(const days of [7,14]) $('months').add(new Option(days+' 天',-days));
for(let i=1;i<=6;i++) $('months').add(new Option(i+' 个月',i));
function subscriptions(d){
 const prefs=d.subscriptions, sources=$('sources'), target=$('calendar'), previous=target.value;
 sources.replaceChildren();target.replaceChildren();
 if(prefs.months>6&&!Array.from($('months').options).some(o=>+o.value===prefs.months))$('months').add(new Option(prefs.months+' 个月（原设置）',prefs.months));
 $('months').value=prefs.days?-prefs.days:prefs.months;
 $('range').textContent=[d.sync_failed?(d.sync_error||'上次同步失败')+'，已保留缓存':'',d.coverage].filter(Boolean).join(' · ');
 for(const s of prefs.sources){
  const label=document.createElement('label'), role=document.createElement('select');
  label.textContent=s.name+(s.writable?'':'（只读）');role.dataset.id=s.id;
  role.add(new Option('不订阅',0));role.add(new Option('可勾选日程 · 本机记录完成状态',1));role.add(new Option('节日、生日与纪念日',3));role.add(new Option('可勾选日程 · 与所选待办服务同步',4));
  role.value=s.role;label.append(role);sources.append(label);
  if(s.role && s.writable)target.add(new Option(s.name,s.id,false,s.primary));
 }
 if([...target.options].some(o=>o.value===previous))target.value=previous;
 if(!prefs.sources.length)sources.textContent='请先从 Outlook 刷新日历目录。';
 const flags=d.publicCoverage, fallback=d.publicBundled?'使用内置年表':'待下载';
 $('coverage').textContent=d.publicYear+' 年 · 农历与节气'+(flags&1?'已在线更新':fallback)+' · 中国放假与补班'+(flags&2?'已在线更新':fallback);
}
function saveState(){$('save').disabled=writing||(!selected&&!$('calendar').value)}
$('subscriptions').onsubmit=ev=>{ev.preventDefault();submit({op:'subscriptions',months:Math.max(1,+$('months').value),days:Math.max(0,-$('months').value),reset:ev.submitter?.name==='reset',
 sources:[...document.querySelectorAll('#graph-sources select')].map(s=>({id:s.dataset.id,role:Number(s.value)}))})};
async function api(path,body){
 const headers={}, opts={headers,cache:'no-store'};
 if(body){opts.method='POST';headers['Content-Type']='application/json';opts.body=JSON.stringify(body)}
 const r=await manageFetch(path,opts),data=await r.json();if(!r.ok){const error=Error(data.error||'设备请求失败');error.status=r.status;throw error;}return data;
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
let watch=0,lastRevision=0;
function showJobs(d){
 const box=$('jobs');box.replaceChildren();box.hidden=!d.outbox?.length;
 for(const j of d.outbox||[]){
   const row=document.createElement('div');row.className='event';
   const label=document.createElement('strong');label.textContent=j.title;
   const status=document.createElement('small');
   status.textContent=j.issue|| (j.confirmed?'Outlook 已接收，等待刷新':j.active?'正在同步到 Outlook':j.attempted?'已发送，设备会自动核对回执':
      ({create:'新日程已保存到设备',update:'修改已保存到设备',delete:'删除请求已保存到设备'}[j.op]||'已保存到设备')+'，等待同步');
   row.append(label,status);
   const draft=j.op==='create'&&d.events?.find(e=>e.id===j.key);
   if(draft&&!draft.reference&&draft.type!==2)row.append(button(draft.done?'撤销完成':'标记完成',async()=>{
     try{await api('/api/tasks',{op:'event_check',key:j.key,done:!draft.done,revision:d.planner_revision});await load(false)}
     catch(e){document.getElementById('status').textContent=e.message}
   }));
   if(!j.active)row.append(button(j.issue?'放弃本机变更':j.confirmed?'移除本机回执':j.attempted?'停止重试':'撤回待同步变更',async ev=>{
     const uncertain=(j.confirmed||j.attempted)&&!j.issue;
     if(uncertain&&!ev.currentTarget.dataset.armed){ev.currentTarget.dataset.armed='1';ev.currentTarget.textContent='确认移除本机记录，云端可能已保存';return}
     try{await api(url,{op:'withdraw',job:j.job,accept_uncertain:!!uncertain});await load();manageSaved(document.getElementById('status'),'已撤回本机变更')}
     catch(e){document.getElementById('status').textContent=e.message}
   }));
   box.append(row);
 }
}
function monitor(){
 clearTimeout(watch);
 let polls=0;
 const check=async()=>{
  if(document.hidden||!['#calendar','#sync'].includes(location.hash))return;
  try{
   const d=await api(url+'?status=1');
   if(location.hash==='#calendar' && d.revision!==lastRevision && !writing){
     const hadJobs=!$('jobs').hidden;
     await load(false);
     if(hadJobs&&$('jobs').hidden&&d.result==='saved')manageSaved(document.getElementById('status'),'日程已同步到 Outlook');
   }
   if(location.hash==='#sync' && d.result!=='pending'){
      const latest=await api(url);
      $('range').textContent=[latest.sync_failed?latest.sync_error:'',latest.coverage].filter(Boolean).join(' · ');
      $('result').textContent=latest.sync_failed?'订阅已保存在设备，云端刷新稍后重试。':latest.coverage||d.message||'订阅已保存';
   }
   if((d.running||d.result==='pending')&&++polls<10)watch=setTimeout(check,Math.min(15000,3500+polls*1500));
  }catch(e){/* The device keeps the saved work when the browser disconnects. */}
 };
 watch=setTimeout(check,2500);
}
async function load(updateSubscriptions=true){
 const d=await api(url);lastEvents=d.events;lastRevision=d.revision;showJobs(d);if(updateSubscriptions)subscriptions(d);offset=d.offset;$('zone').textContent='设备时区 UTC'+(offset>=0?'+':'−')+Math.floor(Math.abs(offset)/60)+':'+String(Math.abs(offset)%60).padStart(2,'0');
 const list=$('events');list.replaceChildren();
 const now=new Date((d.epoch?d.epoch*1000:Date.now())+offset*60000).toISOString().slice(0,16);
  const older=$('older'), history=$('history');older.replaceChildren();history.hidden=true;
 for(const e of d.events.sort((a,b)=>a.start-b.start||a.m-b.m)){
  if(d.outbox?.some(j=>j.key===e.id&&!j.issue))continue;
  const row=document.createElement('div'),title=document.createElement('strong'),meta=document.createElement('small');
  row.className=e.done?'event done':'event';title.textContent=e.title;const v=local(e);
  meta.textContent=[v.start,e.type?'全天':v.m,'至',v.end,e.type?'':v.n,e.type===2?'节假日':''].join(' ');
  const endStamp=e.type?stamp(e.end,0).slice(0,16):stamp(e.end,e.n,offset).slice(0,16);
  const source=d.subscriptions.sources.find(s=>s.id===e.source);
  if(source)meta.textContent+=' · '+source.name;
  if(!e.done&&!e.reference&&e.type!==2&&endStamp<=now)meta.textContent+=' · 已逾期';
  row.append(title,meta);
  const controls=document.createElement('div');controls.className='buttons';
  if(!e.reference && e.type!==2)controls.append(button(e.done?'撤销完成':'标记完成',async()=>{
    if(writing)return;writing=true;
    try{
      const command={op:'event_check',key:e.id,done:!e.done,revision:d.planner_revision};
      try{await api('/api/tasks',command)}catch(conflict){
        if(conflict.status!==409)throw conflict;
        const fresh=await api(url),item=fresh.events.find(v=>v.id===e.id);
        if(!item||item.etag!==e.etag||item.reference||item.type===2)throw conflict;
        if(item.done!==command.done){command.revision=fresh.planner_revision;await api('/api/tasks',command)}
      }
      await load();manageSaved(document.getElementById('status'),'完成状态已更新')}
    catch(err){document.getElementById('status').textContent=err.message}finally{writing=false}
  }));
  if(e.etag){
   controls.append(button('编辑',()=>{if(!writing){fill(e);$('title').focus()}}),button('删除',()=>{if(!writing&&confirm('从 Outlook 删除「'+e.title+'」？'))submit({op:'delete',id:e.id,etag:e.etag})}));}
  if(controls.childElementCount)row.append(controls);
  const folded = e.done && e.completed_date > 0 && e.completed_date <= d.fold_cutoff;
    (folded ? older : list).append(row);
 }
  history.hidden = older.childElementCount === 0;
  $('history-label').textContent='三天前及更早完成（'+older.childElementCount+'）';
 if(!d.events.length&&!d.outbox?.length)list.textContent=d.sync_failed?'上次读取失败，暂无可显示的缓存。请点「刷新」重试。':d.coverage?'当前订阅范围内没有日程。':'尚无查询结果，请点「刷新」查询 Outlook。';
 else if(d.sync_failed)$('zone').textContent+=' · 上次同步失败，当前显示缓存';
 if(!d.linked)document.getElementById('status').textContent='请在同步设置中连接 Outlook 账号。';
}
function job(){return Array.from(crypto.getRandomValues(new Uint8Array(16)),n=>n.toString(16).padStart(2,'0')).join('')}
async function submit(fields){
 if(writing)return;
 const subs=fields.op==='subscriptions', feedback=subs?$('result'):document.getElementById('status');
 const controls=subs?[...$('subscriptions').querySelectorAll('button,select')]:[];controls.forEach(c=>c.disabled=true);
 const signature=JSON.stringify(fields);
 if(!retryBody||retryBody.signature!==signature)retryBody={signature,data:{...fields,job:job()}};
 const body=retryBody.data;writing=true;saveState();feedback.textContent='正在保存到设备…';
 try{
  await api(url,body);retryBody=null;
  if(['create','update','delete'].includes(fields.op))fill(null);
  manageSaved(feedback,subs?'订阅已保存，设备会自动刷新':fields.op==='sync'?'已安排日历刷新，可继续操作':'已保存到设备，将自动同步到 Outlook');
  try{await load()}catch(e){feedback.textContent='已保存到设备。下次打开页面可查看同步进度。'}
  monitor();
 }catch(e){feedback.textContent=e.message}finally{controls.forEach(c=>c.disabled=false);writing=false;saveState()}
}
$('edit').onsubmit=async ev=>{ev.preventDefault();
 const all=$('all').checked, title=$('title').value.trim(), ed=dateNum($('end').value);
 if(!title||new TextEncoder().encode(title).length>120){document.getElementById('status').textContent='标题限 1–120 个 UTF-8 字节';return}
 const fields={op:selected?'update':'create',id:selected?.id||'',etag:selected?.etag||'',title,
  start:dateNum($('start').value),m:all?0:minutes($('m').value),end:all?dateNum(stamp(ed,0,1440).slice(0,10)):ed,
  n:all?0:minutes($('n').value),type:all?1:0,offset};
 if(!selected)fields.calendar=$('calendar').value;
 submit(fields);
};
$('new').onclick=()=>{if(!writing){fill(null);$('title').focus()}};
$('all').onchange=times;$('cancel').onclick=()=>{if(!writing)fill(null)};
$('reload').onclick=()=>submit({op:'sync'});

 async function open(key){
  await load();if(!$('jobs').hidden)monitor();
  if(key){const event=lastEvents.find(e=>e.id===key);if(!event)throw Error('关联日程已变化，请刷新日历');fill(event)}
  else if(!selected&&!writing)fill(null);
 }
 return {open};
})();
startAgenda();
</script>)GRAPH"
