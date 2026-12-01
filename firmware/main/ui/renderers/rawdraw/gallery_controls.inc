R"JS(
const W=400, H=300;
const $=id=>document.getElementById(id);
const panels=['album','upload','settings'];
const fields={title:63,date:23,location:63,body:255};
const selected=new Set(), images=new Map();
let photos=[], listed=false, loading=false, selecting=false, active=null;
let busy=false, ended=false, listVersion=0, savedInterval=null, readingSettings=false;
let converted=null, previewVersion=0;

function controls() {
  $('reload').disabled=busy||loading;
  $('choose').disabled=busy||loading||!photos.length;
  $('choose').textContent=selecting?'取消选择':'选择';
  $('selection').hidden=!selecting;
  $('selectedCount').textContent='已选 '+selected.size+' 张';
  $('all').textContent=selected.size===photos.length?'取消全选':'全选';
  $('all').disabled=busy||loading;
  $('batch').disabled=busy||loading||!selected.size;
  $('send').disabled=busy||!converted;
  for(const id of ['file','format','stop','sleep','close','show','remove','retrySettings']) $(id).disabled=busy;
  $('interval').disabled=busy||savedInterval===null;
  $('saveInterval').disabled=busy||savedInterval===null||Number($('interval').value)===savedInterval;
  for(const tile of $('photos').children)tile.disabled=busy||loading;
  for(const name of Object.keys(fields)) $('meta').elements[name].disabled=busy;
  $('saveMeta').disabled=busy||!dirty();
  const index=photos.indexOf(active);
  $('position').textContent=index<0?'':(index+1)+' / '+photos.length;
  $('up').disabled=busy||index<=0;
  $('down').disabled=busy||index<0||index>=photos.length-1;
}
function dirty() {
  return active && Object.keys(fields).some(name=>$('meta').elements[name].value!==(active[name]||''));
}
function route() {
  const hash=location.hash.slice(1), view=panels.includes(hash)?hash:'album';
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
    selecting=selecting&&photos.length>0;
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
  $('empty').hidden=!!photos.length;
  $('count').textContent=photos.length+' 张';
  for(const p of photos) {
    const tile=document.createElement('button');
    tile.className='tile';tile.dataset.id=p.id;
    tile.innerHTML='<span class="frame" aria-hidden="true"><small>正在读取预览…</small></span><span class="caption"><strong></strong><small></small></span>';
    tile.querySelector('strong').textContent=p.title||'未命名照片';
    tile.querySelector('.caption small').textContent=[p.date,p.location].filter(Boolean).join(' · ');
    tile.onclick=()=>{
      if(busy||loading)return;
      if(!selecting){openDetail(p);return}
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
    if(selecting) tile.setAttribute('aria-pressed',String(selected.has(tile.dataset.id)));
    else tile.removeAttribute('aria-pressed');
  }
  controls();
}
$('choose').onclick=()=>{selecting=!selecting;selected.clear();updateSelection()};
$('all').onclick=()=>{
  const all=selected.size===photos.length;
  selected.clear();if(!all)for(const p of photos)selected.add(p.id);
  updateSelection();
};
$('reload').onclick=()=>loadAlbum(true);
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
function move(delta) {
  action('detailNote',async()=>{
    const index=photos.indexOf(active);
    if(index<0||index+delta<0||index+delta>=photos.length)return;
    const id=active.id, hasDraft=dirty();
    await write('/photos/move',jsonPost({id,delta}));
    photos.splice(index,1);photos.splice(index+delta,0,active);
    renderAlbum();
    if(!await loadAlbum()) {
      $('detailNote').textContent='顺序已保存。返回相册后可点「刷新」核对。';return;
    }
    active=photos.find(p=>p.id===id);
    if(!active){$('detail').close();$('albumNote').textContent='这张照片已从设备移除。';return}
    if(!hasDraft)for(const name of Object.keys(fields))$('meta').elements[name].value=active[name]||'';
    manageSaved($('detailNote'),'轮播顺序已保存');
  });
}
$('up').onclick=()=>move(-1);$('down').onclick=()=>move(1);
function removePhotos(ids,single) {
  if(!ids.length||!confirm('从设备永久删除'+(single?'这张照片':'所选的 '+ids.length+' 张照片')+'？'))return;
  const note=single?'detailNote':'albumNote';
  action(note,async()=>{
    let removed=0;
    for(const id of ids) {
      try {await write('/photo?id='+encodeURIComponent(id),{method:'DELETE'})}
      catch(e){throw Error((single?'':'已确认删除 '+removed+' 张，其余仍保留选中。')+e.message)}
      photos=photos.filter(p=>p.id!==id);
      selected.delete(id);images.delete(id);removed++;
      if(!single)$('albumNote').textContent='已删除 '+removed+' / '+ids.length+' 张';
    }
    selecting=false;
    if(single)$('detail').close();
    manageSaved($('albumNote'),'已删除 '+removed+' 张照片');
  }).finally(renderAlbum);
}
$('remove').onclick=()=>removePhotos([active.id],true);
$('batch').onclick=()=>removePhotos([...selected],false);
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
function stopService(sleep) {
  if(!confirm(sleep?'关闭网页管理和 Wi-Fi，让设备休眠？':'结束本次网页管理？'))return;
  action('endNote',async()=>{
    await write('/settings',jsonPost(sleep?{service_enabled:false,wifi_enabled:false,sleep:true}:{service_enabled:false}));
    endSession(sleep?'设备正在休眠':'网页管理已关闭');
  });
}
$('stop').onclick=()=>stopService(false);$('sleep').onclick=()=>stopService(true);
window.addEventListener('hashchange',route);
prepareUpload();route();
)JS"
