R"GRAPH(<section id="graph-panel" class="workspace" hidden><form id="graph-edit" class="item-form"><h2 id="graph-heading">新建日程</h2><label id="graph-destination">保存到 <select id="graph-calendar" required></select></label>
<label>标题<input id="graph-title" maxlength="120" required></label><label><input id="graph-all" type="checkbox"> 全天</label>
<div class="dates"><label>开始日期<input id="graph-start" type="date" required></label><label><span id="graph-end-label">结束日期</span><input id="graph-end" type="date" required></label>
<label class="timed">开始时间<input id="graph-m" type="time"></label><label class="timed">结束时间<input id="graph-n" type="time"></label></div>
<div class="buttons"><button class="primary" id="graph-save">保存日程</button><button type="button" id="graph-cancel">清空</button></div></form>
<section class="records"><div class="bar"><h2>日程列表</h2><div><button id="graph-new" type="button">新建</button> <button id="graph-reload">刷新</button></div></div><p id="graph-zone"></p><div id="graph-events"></div>
<details id="graph-history" hidden><summary id="graph-history-label"></summary><div id="graph-older"></div></details></section></section><script>
const graphCalendar=(()=>{
'use strict';
const $=id=>document.getElementById('graph-'+id), url='/api/outlook/events';
let lastEvents=[],offset=0,selected=null,writing=false,retryBody=null;
for(let i=1;i<=12;i++) $('months').add(new Option(i+' 个月',i));
function subscriptions(d){
 const prefs=d.subscriptions, sources=$('sources'), target=$('calendar'), previous=target.value;
 sources.replaceChildren();target.replaceChildren();$('months').value=prefs.months;
 for(const s of prefs.sources){
  const label=document.createElement('label'), role=document.createElement('select');
  label.textContent=s.name+(s.writable?'':'（只读）');role.dataset.id=s.id;
  role.add(new Option('不订阅',0));role.add(new Option('可勾选日程',1));role.add(new Option('节日、生日与纪念日',3));role.add(new Option('同步到所选待办服务',4));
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
async function load(){
 const d=await api(url);lastEvents=d.events;subscriptions(d);offset=d.offset;$('zone').textContent='设备时区 UTC'+(offset>=0?'+':'−')+Math.floor(Math.abs(offset)/60)+':'+String(Math.abs(offset)%60).padStart(2,'0');
 const list=$('events');list.replaceChildren();
  const older=$('older'), history=$('history');older.replaceChildren();history.hidden=true;
 for(const e of d.events.sort((a,b)=>a.start-b.start||a.m-b.m)){
  const row=document.createElement('div'),title=document.createElement('strong'),meta=document.createElement('small');
  row.className=e.done?'event done':'event';title.textContent=e.title;const v=local(e);
  meta.textContent=[v.start,e.type?'全天':v.m,'至',v.end,e.type?'':v.n,e.type===2?'节假日':''].join(' ');
  row.append(title,meta);
  if(!e.reference && e.type!==2)row.append(button(e.done?'撤销完成':'标记完成',async()=>{
    if(writing)return;writing=true;
    try{
      const command={op:'event_check',key:e.id,done:!e.done,revision:d.planner_revision};
      try{await api('/api/tasks',command)}catch(conflict){
        if(conflict.status!==409)throw conflict;
        const fresh=await api(url),item=fresh.events.find(v=>v.id===e.id);
        if(!item||item.etag!==e.etag||item.reference||item.type===2)throw conflict;
        if(item.done!==command.done){command.revision=fresh.planner_revision;await api('/api/tasks',command)}
      }
      await load();document.getElementById('status').textContent='完成状态已保存'}
    catch(err){document.getElementById('status').textContent=err.message}finally{writing=false}
  }));
  if(e.etag){const controls=document.createElement('div');controls.className='buttons';
   controls.append(button('编辑',()=>{if(!writing){fill(e);$('title').focus()}}),button('删除',()=>{if(!writing&&confirm('从 Outlook 删除「'+e.title+'」？'))submit({op:'delete',id:e.id,etag:e.etag})}));row.append(controls)}
  const folded = e.done && e.completed_date > 0 && e.completed_date <= d.fold_cutoff;
    (folded ? older : list).append(row);
 }
  history.hidden = older.childElementCount === 0;
  $('history-label').textContent='三天前及更早完成（'+older.childElementCount+'）';
 if(!d.events.length)list.textContent='当前同步范围内没有日程。';
 if(!d.linked)document.getElementById('status').textContent='请在同步设置绑定 Outlook，并在设备上完成登录。';
}
function job(){return Array.from(crypto.getRandomValues(new Uint8Array(16)),n=>n.toString(16).padStart(2,'0')).join('')}
async function submit(fields){
 if(writing)return;
 const signature=JSON.stringify(fields);
 if(!retryBody||retryBody.signature!==signature)retryBody={signature,data:{...fields,job:job()}};
 const body=retryBody.data;writing=true;$('save').disabled=true;document.getElementById('status').textContent=['sync','subscriptions'].includes(fields.op)?'正在同步日历…':'正在写入 Outlook…';
 try{
  await api(url,body);
  for(let i=0;i<170;i++){
   await new Promise(r=>setTimeout(r,1500));
   const s=await api(url+'?status=1');
   if(s.job!==body.job)throw Error('设备会话已更新，请重读缓存核对结果。');
   if(s.result==='pending')continue;
   if(s.result!=='saved')throw Error(s.message||'写入失败');
   await load();if(fields.op!=='sync')fill(null);else retryBody=null;
   document.getElementById('status').textContent=!['sync','subscriptions'].includes(fields.op)&&s.message.startsWith('已同步')?'Outlook 已保存，设备已同步。':s.message;return;
  }
  throw Error('仍在等待设备，请稍后核对结果。');
 }catch(e){document.getElementById('status').textContent=e.message}finally{writing=false;saveState()}
}
$('edit').onsubmit=ev=>{ev.preventDefault();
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
  await load();
  if(key){const event=lastEvents.find(e=>e.id===key);if(!event)throw Error('关联日程已变化，请刷新日历');fill(event)}
  else if(!selected&&!writing)fill(null);
 }
 return {open};
})();
startAgenda();
</script>)GRAPH"
