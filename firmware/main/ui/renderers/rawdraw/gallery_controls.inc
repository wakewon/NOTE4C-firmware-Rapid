R"JS(
const W=400, H=300;
const $=id=>document.getElementById(id);
const panels=['album','upload','settings'];
const fields={title:63,date:23,location:63,body:255};
const selected=new Set(), images=new Map();
let photos=[], listed=false, loading=false, draft=null, active=null;
let busy=false, ended=false, listVersion=0, savedInterval=null, readingSettings=false;
let historySteps=[], drag=null, ignoreClickUntil=0;
const albumIds=()=>photos.map(photo=>photo.id);
const changed=()=>draft!==null && !sameOrder(draft,albumIds());
const sameOrder=(a,b)=>a.length===b.length&&a.every((id,i)=>id===b[i]);
let converted=null, previewVersion=0;

function controls() {
  $('reload').disabled=busy||loading;
  $('choose').disabled=busy||loading||(!photos.length&&!draft);
  $('choose').textContent=draft?'退出编辑':'编辑相册';
  $('choose').setAttribute('aria-expanded',String(!!draft));
  $('selection').hidden=!draft;
  if(draft){
    $('selectedCount').textContent='已选 '+selected.size+' 张';
    $('all').textContent=selected.size===draft.length&&draft.length?'取消全选':'全选';
    $('all').disabled=busy||!draft.length;
    $('batch').disabled=busy||!selected.size;
    $('earlier').disabled=busy||!canMove(-1);
    $('later').disabled=busy||!canMove(1);
    $('apply').disabled=busy||!changed();
    $('undo').disabled=busy||!historySteps.length;
    const removed=photos.length-draft.length;
    $('changes').textContent=removed?'待删除 '+removed+' 张':changed()?'顺序尚未应用':'';
  }
  $('send').disabled=busy||!converted;
  for(const id of ['file','format','close','show','remove','retrySettings']) $(id).disabled=busy;
  $('interval').disabled=busy||savedInterval===null;
  $('saveInterval').disabled=busy||savedInterval===null||Number($('interval').value)===savedInterval;
  for(const tile of $('photos').children)tile.disabled=busy||loading;
  for(const name of Object.keys(fields)) $('meta').elements[name].disabled=busy;
  $('saveMeta').disabled=busy||!dirty();

}
function dirty() {
  return active && Object.keys(fields).some(name=>$('meta').elements[name].value!==(active[name]||''));
}
function route() {
  const hash=location.hash.slice(1), view=panels.includes(hash)?hash:'album';
  if(view!=='album' && draft){
    if(busy || !leaveEdit()) {history.replaceState(null,'','#album');return}
  }
  for(const id of panels) {
    $(id).hidden=ended||view!==id;
    const link=document.querySelector('.tabs a[href="#'+id+'"]');
    if(id===view) link.setAttribute('aria-current','page'); else link.removeAttribute('aria-current');
  }
  if(ended)return;
  if(view==='album'){
    if(!listed&&!loading) loadAlbum();
    else if(!observer){
      for(const tile of $('photos').children)if(!tile.querySelector('canvas'))visibleTiles.add(tile);
      paintVisible();
    }
  }
  if(view==='settings'&&savedInterval===null&&!readingSettings) loadSettings();
}
async function write(url,options) {
  let response,data;
  try {
    response=await manageFetch(url,options);
    data=await response.json();
  } catch(error) {throw Error('未收到设备回执，请先核对设备上的结果。')}
  if(!response.ok||!data.success) {
    if(response.status===409 && data.error==='album_changed')throw Error('设备相册已由其他操作更改。请点「刷新」载入最新顺序后再编辑。');
    if(url==='/photos/layout')throw Error('设备暂未确认更改。可重试「应用到设备」，或刷新核对。');
    if(data.error==='not_found')throw Error('这张照片已移除，请刷新相册。');
    if(url.startsWith('/upload')) throw Error('设备未能保存图片，请检查相册容量和剩余空间。');
    throw Error('设备未能完成操作，请刷新后重试。');
  }
  return data;
}
const jsonPost=data=>({method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(data)});
async function action(note,run) {
  if(busy||ended)return;
  busy=true;controls();$(note).textContent='正在提交…';
  try {await run()} catch(e) {$(note).textContent=e.message}
  finally {busy=false;controls()}
}
async function loadAlbum(fresh=false) {
  const version=++listVersion;
  loading=true;controls();$('albumNote').textContent='正在读取相册…';
  try {
    const response=await manageFetch('/photos');
    if(!response.ok)throw Error();
    const data=await response.json();
    if(!Array.isArray(data.photos)) throw Error();
    if(version!==listVersion)return false;
    photos=data.photos;listed=true;
    const ids=new Set(photos.map(p=>p.id));
    for(const id of selected) if(!ids.has(id))selected.delete(id);
    for(const id of images.keys()) if(fresh||!ids.has(id))images.delete(id);

    renderAlbum();$('albumNote').textContent='';return true;
  } catch(e) {if(version===listVersion)$('albumNote').textContent='相册读取失败，请点「刷新」重试。'}
  finally {if(version===listVersion){loading=false;controls()}}
}
function pixels(photo) {
  if(!images.has(photo.id)) {
    const request=(async()=>{
      const res=await manageFetch('/photo?id='+encodeURIComponent(photo.id));
      if(!res.ok)throw Error();
      const bytes=new Uint8Array(await res.arrayBuffer());
      if(!bytes.length||bytes.length!==photo.size)throw Error();
      return bytes;
    })();
    images.set(photo.id,request);
    request.catch(()=>{if(images.get(photo.id)===request)images.delete(photo.id)});
  }
  return images.get(photo.id);
}
function drawPhoto(photo,bytes,canvas) {
  paintPixels(bytes,canvas,photo.format==='bwry2bpp');
  canvas.hidden=false;
}
const visibleTiles=new Set();
let painting=false;
async function paintVisible() {
  if(painting)return;
  painting=true;
  try {
    for(const tile of visibleTiles) {
      visibleTiles.delete(tile);
      if(ended||!tile.isConnected||$('album').hidden)continue;
      const photo=photos.find(p=>p.id===tile.dataset.id);
      if(!photo)continue;
      const hint=tile.querySelector('.frame small');
      try {
        const bytes=await pixels(photo);
        if(!tile.isConnected)continue;
        const canvas=document.createElement('canvas');
        canvas.width=W;canvas.height=H;
        drawPhoto(photo,bytes,canvas);hint.replaceWith(canvas);
      } catch(e) {hint.textContent='预览读取失败'}
      if(observer)observer.unobserve(tile);
    }
  } finally {painting=false}
}
const observer=typeof IntersectionObserver==='undefined'?null:new IntersectionObserver(entries=>{
  for(const entry of entries) {
    if(entry.isIntersecting) visibleTiles.add(entry.target); else visibleTiles.delete(entry.target);
  }
  paintVisible();
});
function renderAlbum() {
  if(observer)observer.disconnect();
  visibleTiles.clear();
  $('photos').replaceChildren();
  $('empty').hidden=!!photos.length||!!draft;
  $('count').textContent=photos.length+' 张';
  for(const p of draft?draft.map(id=>photos.find(photo=>photo.id===id)):photos) {
    const tile=document.createElement('button');
    tile.className='tile';tile.dataset.id=p.id;
    tile.innerHTML='<span class="grip" aria-hidden="true" title="拖动调整顺序">⠿</span><span class="frame" aria-hidden="true"><small>正在读取预览…</small></span><span class="caption"><strong></strong><small></small></span>';
    tile.querySelector('strong').textContent=p.title||'未命名照片';
    tile.querySelector('.caption small').textContent=[p.date,p.location].filter(Boolean).join(' · ');
    tile.onclick=()=>{
      if(busy||loading||performance.now()<ignoreClickUntil)return;
      if(!draft){openDetail(p);return}
      if(selected.has(p.id))selected.delete(p.id);else selected.add(p.id);
      updateSelection();
    };
    $('photos').appendChild(tile);
    if(observer)observer.observe(tile);else visibleTiles.add(tile);
  }
  if(!observer)paintVisible();
  updateSelection();
}
function updateSelection() {
  for(const tile of $('photos').children) {
    if(draft) tile.setAttribute('aria-pressed',String(selected.has(tile.dataset.id)));
    else tile.removeAttribute('aria-pressed');
  }
  controls();
}
function finishEdit(){
  draft=null;historySteps=[];selected.clear();renderAlbum();
}
function leaveEdit(){
  if(changed()&&!confirm('放弃尚未应用的相册更改？'))return false;
  finishEdit();return true;
}
$('choose').onclick=()=>{
  if(draft){leaveEdit();return}
  draft=albumIds();selected.clear();historySteps=[];$('albumNote').textContent='';renderAlbum();
};
$('all').onclick=()=>{
  const all=selected.size===draft.length;
  selected.clear();if(!all)for(const id of draft)selected.add(id);
  updateSelection();
};
$('reload').onclick=()=>{if(!draft||leaveEdit())loadAlbum(true)};
function stage(next){
  if(sameOrder(next,draft))return;
  historySteps.push(draft);draft=next;selected.forEach(id=>{if(!next.includes(id))selected.delete(id)});
  $('albumNote').textContent='';renderAlbum();
}
$('undo').onclick=()=>{draft=historySteps.pop();selected.clear();renderAlbum()};
function canMove(step) {
  return draft.some((id,i)=>selected.has(id)&&draft[i+step]&&!selected.has(draft[i+step]));
}
function moveSelected(step){
  const next=draft.slice();
  for(let i=step<0?1:next.length-2; i>=0&&i<next.length;i-=step){
    if(selected.has(next[i])&&next[i+step]&&!selected.has(next[i+step]))
      [next[i],next[i+step]]=[next[i+step],next[i]];
  }
  stage(next);
}
$('earlier').onclick=()=>moveSelected(-1);$('later').onclick=()=>moveSelected(1);
$('batch').onclick=()=>stage(draft.filter(id=>!selected.has(id)));
$('apply').onclick=()=>{
  if(!changed())return;
  const removed=photos.length-draft.length;
  if(removed&&!confirm('应用本次更改，并从设备永久删除 '+removed+' 张照片？'))return;
  action('albumNote',async()=>{
    await write('/photos/layout',jsonPost({base:albumIds(),keep:draft}));
    photos=draft.map(id=>photos.find(p=>p.id===id));
    for(const id of images.keys())if(!draft.includes(id))images.delete(id);
    finishEdit();manageSaved($('albumNote'),'相册更改已应用');
  });
};
const grid=$('photos');
function hoverDrop(x,y){
  const target=document.elementFromPoint(x,y)?.closest('.tile');
  grid.querySelector('.drop')?.classList.remove('drop');
  drag.target=target&&grid.contains(target)&&!drag.group.includes(target.dataset.id)?target:null;
  drag.target?.classList.add('drop');
}
function autoScroll(){
  if(!drag)return;
  const speed=drag.y<68?-10:drag.y>innerHeight-68?10:0;
  if(speed){window.scrollBy(0,speed);hoverDrop(drag.x,drag.y)}
  drag.frame=requestAnimationFrame(autoScroll);
}
grid.onpointerdown=e=>{
  if(!draft||busy||drag||e.button!==0||!e.target.closest('.grip'))return;
  const tile=e.target.closest('.tile'),id=tile.dataset.id;
  drag={pointer:e.pointerId,group:selected.has(id)?draft.filter(id=>selected.has(id)):[id],id,x:e.clientX,y:e.clientY,target:null};
  grid.setPointerCapture(e.pointerId);tile.classList.add('dragging');e.preventDefault();
};
grid.onpointermove=e=>{
  if(!drag||drag.pointer!==e.pointerId)return;
  drag.x=e.clientX;drag.y=e.clientY;hoverDrop(drag.x,drag.y);
  if(!drag.frame)drag.frame=requestAnimationFrame(autoScroll);
};
function endDrag(e){
  if(!drag||e.pointerId!==drag.pointer)return;
  if(e.type==='pointerup')hoverDrop(e.clientX,e.clientY);
  const {id,group,target,frame}=drag;drag=null;cancelAnimationFrame(frame);
  grid.querySelector('.dragging')?.classList.remove('dragging');target?.classList.remove('drop');
  if(grid.hasPointerCapture(e.pointerId))grid.releasePointerCapture(e.pointerId);
  ignoreClickUntil=performance.now()+160;
  if(e.type!=='pointerup'||!target)return;
  const dest=target.dataset.id,next=draft.filter(item=>!group.includes(item));
  const index=next.indexOf(dest)+(draft.indexOf(dest)>draft.indexOf(id)?1:0);
  next.splice(index,0,...group);stage(next);
}
grid.onpointerup=grid.onpointercancel=grid.onlostpointercapture=endDrag;
window.addEventListener('beforeunload',e=>{if(changed()){e.preventDefault();e.returnValue=''}});
function openDetail(p) {
  active=p;
  for(const name of Object.keys(fields))$('meta').elements[name].value=p[name]||'';
  $('detailNote').textContent='';$('bigHint').textContent='正在读取预览…';$('big').hidden=true;
  controls();$('detail').showModal();
  pixels(p).then(bytes=>{
    if(active===p){drawPhoto(p,bytes,$('big'));$('bigHint').textContent=''}
  }).catch(()=>{if(active===p)$('bigHint').textContent='预览读取失败，可返回相册刷新'});
}
function dismissDetail() {
  if(busy || (dirty()&&!confirm('放弃尚未保存的照片资料？')))return;
  $('detail').close();
}
$('close').onclick=dismissDetail;
$('detail').oncancel=e=>{e.preventDefault();dismissDetail()};
$('detail').onclose=()=>{
  const id=active?.id;active=null;
  const target=Array.from($('photos').children).find(tile=>tile.dataset.id===id);
  if(target&&!ended)target.focus({preventScroll:true});
  else if(!ended)$('reload').focus({preventScroll:true});
};
$('meta').oninput=controls;
$('meta').onsubmit=e=>{
  e.preventDefault();
  if(!active||!dirty())return;
  const values={};
  for(const [name,max] of Object.entries(fields)) {
    const input=$('meta').elements[name];values[name]=input.value;
    if(new Blob([input.value]).size>max) {
      $('detailNote').textContent=input.labels[0].firstChild.textContent+'太长，请缩短后保存（最多 '+max+' 字节）。';
      input.focus();return;
    }
  }
  action('detailNote',async()=>{
    await write('/photo/meta',jsonPost({id:active.id,...values}));
    Object.assign(active,values);renderAlbum();
    // Storage fills in empty fields and normalizes dates. Read its canonical values.
    const id=active.id;
    $('detail').close();
    if(await loadAlbum()) {
      manageSaved($('albumNote'),'照片资料已保存');
      const tile=Array.from($('photos').children).find(item=>item.dataset.id===id);
      requestAnimationFrame(()=>tile?.focus({preventScroll:true}));
    } else $('albumNote').textContent='照片资料已保存，相册未能重新读取。请点「刷新」。';
  });
};
$('remove').onclick=()=>{
  if(!active||!confirm('从设备永久删除这张照片？'))return;
  action('detailNote',async()=>{
    const id=active.id;
    await write('/photo?id='+encodeURIComponent(id),{method:'DELETE'});
    photos=photos.filter(p=>p.id!==id);images.delete(id);$('detail').close();renderAlbum();
    manageSaved($('albumNote'),'照片已删除');
  });
};
function endSession(message) {
  ended=true;visibleTiles.clear();if(observer)observer.disconnect();
  if($('detail').open)$('detail').close();
  document.querySelector('.tabs').hidden=true;
  $('ended').hidden=false;$('ended').textContent=message+'。再次管理时，请在设备上重新打开网页管理。';route();
}
$('show').onclick=()=>{
  if(!confirm((dirty()?'未保存的资料将丢失。':'')+'在墨水屏上展示这张照片并结束网页管理？'))return;
  action('detailNote',async()=>{
    await write('/photo/show',jsonPost({id:active.id}));
    endSession('设备已接受展示请求');
  });
};
async function prepareUpload() {
  const version=++previewVersion, file=$('file').files[0], format=$('format').value;
  converted=null;controls();$('preview').hidden=true;$('viewSaved').hidden=true;
  $('fit').textContent=format==='bwry2bpp'?'居中裁切，铺满屏幕。':'保留整张图片，空白处填白。';
  $('previewHint').textContent='墨水屏预览 · 400 × 300';$('uploadNote').textContent='';
  if(!file)return;
  $('previewHint').textContent='正在转换图片…';
  try {
    const bytes=await convert(file,format,stage=>{if(version===previewVersion)$('previewHint').textContent='正在转换 · '+stage});
    if(version!==previewVersion)return;
    paintPixels(bytes,$('preview'),format==='bwry2bpp');$('preview').hidden=false;
    $('previewHint').textContent='';converted=bytes;controls();
  } catch(e){if(version===previewVersion)$('previewHint').textContent='无法读取图片，请重新选择 JPG、PNG 或 WebP 图片。'}
}
$('file').onchange=prepareUpload;$('format').onchange=prepareUpload;
$('send').onclick=()=>{
  if(!converted)return;
  action('uploadNote',async()=>{
    const data=await write('/upload?format='+encodeURIComponent($('format').value),{
      method:'POST',headers:{'Content-Type':'application/octet-stream'},body:converted
    });
    if(data.id)images.set(data.id,Promise.resolve(converted));
    $('file').value='';converted=null;$('viewSaved').hidden=false;
    manageSaved($('uploadNote'),'图片已保存到设备');
    loadAlbum();
  });
};
async function loadSettings() {
  readingSettings=true;$('retrySettings').hidden=true;$('settingsNote').textContent='正在读取轮播设置…';
  try {
    const response=await manageFetch('/settings');
    const data=await response.json();
    if(!response.ok||!data.success||![0,5,10,30].includes(data.slideshow_interval))throw Error();
    savedInterval=data.slideshow_interval;$('interval').value=String(savedInterval);
    $('settingsNote').textContent='';
  } catch(e){$('retrySettings').hidden=false;$('settingsNote').textContent='无法读取轮播设置。'}
  finally{readingSettings=false;controls()}
}
$('retrySettings').onclick=loadSettings;$('interval').onchange=controls;
$('saveInterval').onclick=()=>action('settingsNote',async()=>{
  const value=Number($('interval').value);
  await write('/settings',jsonPost({slideshow_interval:value}));
  savedInterval=value;manageSaved($('settingsNote'),value?'轮播间隔已设为 '+value+' 分钟':'轮播已关闭');
});
window.addEventListener('hashchange',route);
prepareUpload();route();
)JS"
