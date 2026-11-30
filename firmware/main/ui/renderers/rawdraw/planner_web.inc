R"PLANNER(<!doctype html>
<html lang="zh-Hans"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<link rel="icon" href="data:,"><title>日程手册 · 待办管理</title>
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
</style></head><body><main>
<header><h1>日程手册</h1><nav aria-label="设备管理"><a href="/">设备首页</a><a href="/gallery">相册传图</a></nav></header>
<form id="editor"><h2 id="form-title">添加事项</h2>
<label>事项<input id="title" type="text" required maxlength="120" autocomplete="off" placeholder="待办内容"></label>
<div class="dates"><label>日期<input id="date" type="date" min="0001-01-01" max="9999-12-31" required></label>
<label><span id="time-label">提醒时间（留空为全天）</span><input id="time" type="time"></label></div>
<label><input id="interval" type="checkbox" aria-controls="ends"> 设置结束时间</label>
<div id="ends" class="dates" hidden><label>结束日期<input id="end-date" type="date" min="0001-01-01" max="9999-12-31"></label>
<label>结束时间<input id="end-time" type="time"></label></div>
<div class="actions"><button id="save" class="primary" type="submit" disabled>保存事项</button><button id="cancel" type="button" hidden>取消编辑</button></div></form>
<div class="summary"><h2>全部事项</h2><button id="reload">刷新</button></div>
<p id="status" role="status" aria-live="polite"></p><div id="tasks"></div>
<details id="history" hidden><summary id="history-label"></summary><div id="older"></div></details>
<footer><h2>时间与时区</h2><p id="clock-state">正在读取设备时间…</p>
<label>时区<select id="zone"></select></label>
<div class="actions"><button id="save-zone" type="button">保存时区</button></div>
<small>设备联网后自动校准时间，无需手动设置。时区为固定偏移，不随夏令时切换。</small></footer>
<footer><h2>Outlook 日历</h2><p><a href="/calendar">打开 Outlook 日历编辑器</a></p>
<p>进入「设置 → 日程 → Outlook 日历」登录或同步。设备通过 Wi-Fi 自动读取日历。</p>
<details><summary>账号配置</summary><p>打开「设置 → 网络 → 语音配置热点」，连接热点后从本页保存 Microsoft Entra 应用 ID。</p>
<label>公共客户端应用 ID<input id="outlook-id" placeholder="xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" maxlength="36"></label>
<div class="actions"><button id="outlook-save">保存应用 ID</button><button id="outlook-forget">解除绑定</button></div>
<p id="outlook-result" role="status"></p></details></footer>
</main><script>
'use strict';
const el=id=>document.getElementById(id);
async function configureOutlook(op){
  if(op==='forget'&&!confirm('解除本机的 Outlook 绑定并清除已下载的日历？'))return;
  const msg=el('outlook-result'), headers={'X-Note4c-Outlook':'1'};
  try{
    let r=await fetch('/api/outlook',{headers,cache:'no-store'}), data=await r.json();
    if(!r.ok)throw Error(data.error);
    r=await fetch('/api/outlook',{method:'POST',headers:{...headers,'Content-Type':'application/json','X-Note4c-CSRF':data.csrf},
      body:JSON.stringify({op,client_id:el('outlook-id').value.trim()})});
    data=await r.json();if(!r.ok)throw Error(data.error);
    msg.textContent=op==='forget'?'已解除绑定':'已保存。退出热点后，在设备日程设置中登录。';
  }catch(e){msg.textContent=e.message}
}
el('outlook-save').onclick=()=>configureOutlook('client');
el('outlook-forget').onclick=()=>configureOutlook('forget');
let revision=null, editId=0, editRevision=0, editDone=false, busy=false, draftChanged=false, offset=480;
const ZONES={'-720':'','-660':'','-600':'夏威夷','-570':'','-540':'阿拉斯加','-480':'洛杉矶 冬令','-420':'丹佛 冬令','-360':'芝加哥 冬令','-300':'纽约 冬令','-240':'纽约 夏令','-210':'','-180':'圣保罗','-120':'','-60':'','0':'伦敦 冬令','60':'巴黎 冬令','120':'巴黎 夏令','180':'莫斯科','210':'德黑兰','240':'迪拜','270':'喀布尔','300':'卡拉奇','330':'印度','345':'加德满都','360':'达卡','390':'仰光','420':'曼谷 雅加达','480':'北京 台北 新加坡','525':'','540':'东京 首尔','570':'阿德莱德','600':'悉尼 标准','630':'','660':'','720':'奥克兰 标准','765':'','780':'','840':''};
function zoneLabel(m){const a=Math.abs(m);return 'UTC'+(m<0?'-':'+')+String(Math.floor(a/60)).padStart(2,'0')+':'+String(a%60).padStart(2,'0')}
function localNow(){return new Date(Date.now()+offset*60000)}
function dateText(date){
  const s=String(date).padStart(8,'0');
  return s.slice(0,4)+'-'+s.slice(4,6)+'-'+s.slice(6);
}
function timeText(minutes){
  return minutes<0?'':String(Math.floor(minutes/60)).padStart(2,'0')+':'+String(minutes%60).padStart(2,'0');
}
function updateInterval(){
  const active=el('interval').checked;
  el('ends').hidden=!active;
  el('time-label').textContent=active?'开始时间':'提醒时间（留空为全天）';
  el('time').required=active;
  el('end-date').required=active;
  el('end-time').required=active;
  if(active&&!el('end-date').value)el('end-date').value=el('date').value;
}
function resetEditor(){
  draftChanged=false;editId=0;el('form-title').textContent='添加事项';el('title').value='';el('time').value='';
  el('date').value=localNow().toISOString().slice(0,10);
  el('interval').checked=false;el('end-date').value='';el('end-time').value='';updateInterval();
  el('cancel').hidden=true;
}
function edit(item){
  if(busy || (draftChanged && !confirm('放弃当前草稿并编辑选中的待办？')))return;
  draftChanged=false;editId=item.id;editDone=item.done;editRevision=revision;
  el('form-title').textContent='编辑事项';el('title').value=item.title;
  el('date').value=dateText(item.date);el('time').value=timeText(item.minutes);
  el('interval').checked=!!item.end_date;
  el('end-date').value=item.end_date?dateText(item.end_date):'';
  el('end-time').value=item.end_date?timeText(item.end_minutes):'';updateInterval();
  el('cancel').hidden=false;el('title').focus();
}
function render(tasks,cutoff){
  const list=el('tasks');list.replaceChildren();
  const older=el('older'), history=el('history');older.replaceChildren();history.hidden=true;
  if(!tasks.length){list.textContent='还没有待办。';return}
  for(const item of tasks){
    const row=document.createElement('div');row.className=item.done?'task done':'task';
    const check=document.createElement('input');check.type='checkbox';check.checked=item.done;
    check.setAttribute('aria-label',item.title+' 完成状态');
    check.onchange=()=>{check.checked=item.done;mutate({op:'check',id:item.id,done:!item.done,revision})};
    const body=document.createElement('div');body.className='item';
    const title=document.createElement('strong');title.textContent=item.title;
    const when=document.createElement('time');when.textContent=dateText(item.date)+' · '+(timeText(item.minutes)||'全天');
    if(item.end_date){
      when.textContent+=' — '+(item.end_date===item.date?'':dateText(item.end_date)+' · ')+timeText(item.end_minutes);
    }
    body.append(title,when);
    const change=document.createElement('button');change.textContent='编辑';change.onclick=()=>edit(item);
    const remove=document.createElement('button');remove.textContent='删除';
    remove.onclick=()=>{if(!busy && confirm('删除「'+item.title+'」？'))mutate({op:'remove',id:item.id,revision})};
    row.append(check,body,change,remove);
    const folded = item.done && item.completed_date > 0 && item.completed_date <= cutoff;
    (folded ? older : list).append(row);
  }
  history.hidden = older.childElementCount === 0;
  el('history-label').textContent='三天前及更早完成（'+older.childElementCount+'）';
}
async function load(){
  const res=await fetch('/api/tasks',{cache:'no-store'});
  if(!res.ok)throw Error('读取失败，请检查设备连接后刷新。');
  const data=await res.json();revision=data.revision;
  if(data.utc_offset!==offset){offset=data.utc_offset;if(!editId&&!draftChanged)resetEditor()}
  showClock(data.epoch);
  render(data.tasks,data.fold_cutoff);el('save').disabled=false;
  return data.tasks;
}
async function mutate(command){
  if(busy || (command.op!=='timezone' && revision===null))return;
  busy=true;el('status').textContent='正在提交…';
  const writingDraft=command.op==='add'||command.op==='edit';
  const fields=['title','date','time','interval','end-date','end-time','save','cancel'];
  if(writingDraft)fields.forEach(id=>el(id).disabled=true);
  try{
    const res=await fetch('/api/tasks',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(command)});
    if(res.status===409){
      const latest=await load();
      if(command.op==='edit'){
        const item=latest.find(task=>task.id===editId);
        if(!item){
          editId=0;el('form-title').textContent='另存为新待办';
          throw Error('原待办已删除，草稿已保留，可另存为新待办。');
        }
        editRevision=revision;editDone=item.done;
      }
      throw Error('列表已有更改，请核对最新内容后再提交。');
    }
    if(!res.ok){const e=await res.json();throw Error(e.error||'保存失败')}
    if(command.op==='timezone'){el('status').textContent='时区已保存';setTimeout(reload,800);return}
    if(command.op==='add'||command.op==='edit'||(command.op==='remove' && command.id===editId))resetEditor();
    await load();el('status').textContent='已保存';
  }catch(err){el('status').textContent=err.message}
  finally{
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
  const end_date=interval?civilDate('end-date'):0, end_minutes=interval?minute('end-time'):-1;
  if(interval&&(minutes<0||end_minutes<0||end_date<date||(end_date===date&&end_minutes<=minutes))){
    el('status').textContent='结束时间须晚于开始时间。跨天时请调整结束日期。';return;
  }
  mutate({op:editId?'edit':'add',id:editId,title,date,minutes,end_date,end_minutes,done:editId?editDone:false,
          revision:editId?editRevision:revision});
};
el('editor').oninput=()=>{draftChanged=true};
el('interval').onchange=updateInterval;
el('cancel').onclick=resetEditor;
async function reload(){
  if(busy)return;busy=true;
  try{await load();el('status').textContent=''}catch(err){el('status').textContent=err.message}
  finally{busy=false}
}
el('reload').onclick=reload;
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
resetEditor();reload();
</script></body></html>)PLANNER"
