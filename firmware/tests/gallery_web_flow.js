// Loaded by gallery_web_test.mjs after the actual embedded page and shared management client.
(async()=>{
  if(new URLSearchParams(location.search).has('preview'))return;
  const get=id=>document.getElementById(id);
  const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms));
  const assert=(value,message)=>{if(!value)throw Error(message)};
  async function until(test,message){
    const end=Date.now()+10000;
    while(!test()){if(Date.now()>end)throw Error('Timed out: '+message);await wait(20)}
  }
  const calls=async()=>(await fetch('/qa-calls')).json();
  const tile=id=>document.querySelector('[data-id="'+id+'"]');
  function visit(view){document.querySelector('a[href="#'+view+'"]').click()}
  async function navigate(view){visit(view);await until(()=>!get(view).hidden,'navigate '+view)}
  function layout(){
    assert(document.documentElement.scrollWidth<=innerWidth+1,'horizontal overflow');
    for(const el of document.querySelectorAll('button,.tabs a')){
      if(!el.getClientRects().length)continue;
      assert(el.getBoundingClientRect().height>=40,'touch target '+el.textContent);
    }
  }
  let accept=true;
  window.confirm=()=>accept;
  async function pick(blob,name){
    const dt=new DataTransfer();
    dt.items.add(new File([blob],name,{type:blob.type}));
    get('file').files=dt.files;get('file').dispatchEvent(new Event('change'));
  }
  let report;
  try {
    await until(()=>tile('a')&&!tile('a').disabled,'album');layout();
    tile('a').click();
    assert(get('detail').open&&get('up').disabled,'first photo and sort boundary');
    const title=get('meta').elements.title;
    title.value='猫'.repeat(22);title.dispatchEvent(new Event('input',{bubbles:true}));get('saveMeta').click();
    assert(get('detailNote').textContent.includes('63'),'UTF-8 length on LAN HTTP');
    title.value='临时修改';title.dispatchEvent(new Event('input',{bubbles:true}));
    accept=false;get('close').click();assert(get('detail').open,'dirty close');
    accept=true;get('close').click();await until(()=>!get('detail').open,'discard');
    await wait(30);
    tile('c').click();assert(get('down').disabled,'last photo boundary');
    await until(()=>!get('big').hidden,'detail image');
    get('up').click();
    await until(()=>get('position').textContent==='2 / 3'&&!get('down').disabled,'move');
    title.value='更新后的标题';title.dispatchEvent(new Event('input',{bubbles:true}));get('saveMeta').click();
    await until(()=>!get('detail').open&&tile('c').textContent.includes(title.value)&&!tile('c').disabled,'metadata saved');
    assert(get('photos').children[1]===tile('c'),'server order and title');
    await until(()=>tile('a').querySelector('canvas'),'thumbnail');
    assert((await calls()).filter(c=>c.path==='/photo'&&c.id==='a'&&c.method==='GET').length===1,'thumbnail reused');

    get('choose').click();tile('a').click();tile('b').click();get('reload').click();
    await until(()=>!get('reload').disabled,'reload');
    assert(get('selectedCount').textContent.includes('2'),'selection survives refresh');
    accept=false;get('batch').click();assert(tile('a')&&tile('b'),'cancel deletion');
    accept=true;get('batch').click();get('batch').click();
    await until(()=>!tile('a')&&get('albumNote').textContent.includes('已确认删除 1')&&!get('batch').disabled,'partial delete');
    assert(tile('b').getAttribute('aria-pressed')==='true'&&get('selectedCount').textContent.includes('1'),'unconfirmed selection kept');
    get('batch').click();
    await until(()=>!tile('b')&&!get('choose').disabled,'retry only remaining photo');
    tile('c').click();get('remove').click();await until(()=>!get('empty').hidden,'empty state');

    await navigate('upload');layout();
    await pick(new Blob(['invalid'],{type:'image/png'}),'bad.png');
    await until(()=>get('previewHint').textContent.includes('无法读取'),'invalid upload');
    assert(get('send').disabled,'bad image cannot upload');
    const canvas=document.createElement('canvas');canvas.width=40;canvas.height=16;
    const ctx=canvas.getContext('2d');ctx.fillStyle='#d60000';ctx.fillRect(0,0,40,16);
    const blob=await new Promise(resolve=>canvas.toBlob(resolve));
    await pick(blob,'sample.png');
    get('format').value='1bpp';get('format').dispatchEvent(new Event('change'));
    await until(()=>!get('send').disabled,'black-white conversion');
    await navigate('album');await navigate('upload');
    assert(!get('preview').hidden&&!get('send').disabled,'upload draft across tabs');
    get('send').click();
    await until(()=>get('uploadNote').textContent.includes('未能保存')&&!get('send').disabled,'failed write retains the preview');
    get('send').click();get('send').click();
    await until(()=>!get('viewSaved').hidden&&tile('new-1bpp')&&!get('file').disabled,'black-white saved');
    get('format').value='bwry2bpp';get('format').dispatchEvent(new Event('change'));
    await pick(blob,'colour.png');await until(()=>!get('send').disabled,'09k conversion');
    get('send').click();await until(()=>tile('new-bwry2bpp')&&!get('file').disabled,'four-color saved');
    assert((await calls()).filter(c=>c.path==='/upload').length===3,'one retry and two acknowledged uploads');

    await navigate('settings');layout();
    await until(()=>!get('retrySettings').hidden,'settings load failure');
    assert(get('saveInterval').disabled,'no fabricated default');
    get('retrySettings').click();await until(()=>!get('interval').disabled,'settings recovered');
    assert(get('interval').value==='10','existing interval');
    get('interval').value='30';get('interval').dispatchEvent(new Event('change'));get('saveInterval').click();
    await until(()=>get('settingsNote').textContent.includes('未能完成'),'settings refusal');
    get('saveInterval').click();
    await until(()=>get('settingsNote').textContent.includes('30 分钟'),'settings saved');
    for(const value of [0,5,10]){
      get('interval').value=String(value);get('interval').dispatchEvent(new Event('change'));get('saveInterval').click();
      await until(()=>get('settingsNote').querySelector('.saved-note')&&!get('interval').disabled,'save interval '+value);
    }
    accept=false;get('sleep').click();assert(get('ended').hidden,'cancel sleep');
    await navigate('album');tile('new-bwry2bpp').click();get('show').click();
    assert(get('detail').open,'cancel show');
    accept=true;get('show').click();await until(()=>!get('ended').hidden,'show ends session');
    assert(get('album').hidden&&get('ended').textContent.includes('展示'),'session ended');
    report='PASS gallery navigation, sizing, thumbnails, metadata, order, partial delete, both uploads and slideshow';
  } catch(error){report='FAIL '+error.message+'\n'+error.stack}
  await fetch('/qa-result',{method:'POST',body:report});
  window.webkit?.messageHandlers?.qa?.postMessage(report);
})();
