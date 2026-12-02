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
    if(!get('album').hidden){
      const box=document.querySelector('.album-tools').getBoundingClientRect();
      const tabs=document.querySelector('.tabs').getBoundingClientRect();
      assert(box.top-tabs.bottom>=12,'space below tabs');
      for(const id of ['reload','choose']){
        const rect=get(id).getBoundingClientRect();
        assert(rect.left-box.left>=12&&box.right-rect.right>=12&&rect.top-box.top>=12&&box.bottom-rect.bottom>=12,'toolbar inset '+id);
      }
    }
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
    assert(get('detail').open,'first photo and sort boundary');
    const title=get('meta').elements.title;
    title.value='猫'.repeat(22);title.dispatchEvent(new Event('input',{bubbles:true}));get('saveMeta').click();
    assert(get('detailNote').textContent.includes('63'),'UTF-8 length on LAN HTTP');
    title.value='临时修改';title.dispatchEvent(new Event('input',{bubbles:true}));
    accept=false;get('close').click();assert(get('detail').open,'dirty close');
    accept=true;get('close').click();await until(()=>!get('detail').open,'discard');
    await wait(30);
    tile('c').click();await until(()=>!get('big').hidden,'detail image');
    title.value='更新后的标题';title.dispatchEvent(new Event('input',{bubbles:true}));get('saveMeta').click();
    await until(()=>!get('detail').open&&tile('c').textContent.includes(title.value)&&!tile('c').disabled,'metadata saved');
    assert(get('photos').children[2]===tile('c'),'server order and title');
    await until(()=>tile('a').querySelector('canvas'),'thumbnail');
    assert((await calls()).filter(c=>c.path==='/photo'&&c.id==='a'&&c.method==='GET').length===1,'thumbnail reused');

    const order=()=>[...get('photos').children].map(t=>t.dataset.id).join('');
    const writes=async()=>(await calls()).filter(c=>c.path==='/photos/layout').length;
    get('choose').click();layout();tile('b').click();tile('c').click();get('earlier').click();
    assert(order()==='bca'&&await writes()===0,'group move is local');
    get('batch').click();assert(order()==='a'&&await writes()===0,'staged delete');
    get('undo').click();assert(order()==='bca','undo delete');get('undo').click();
    assert(order()==='abc'&&get('apply').disabled,'undo reorder');
    tile('b').click();get('batch').click();accept=false;get('apply').click();
    assert(await writes()===0,'cancel destructive apply');
    get('choose').click();assert(!get('selection').hidden,'protect unsaved edit');
    accept=true;get('choose').click();assert(order()==='abc','discard draft');
    get('choose').click();tile('a').click();get('later').click();
    get('apply').click();await until(()=>get('albumNote').textContent.includes('暂未确认')&&!get('apply').disabled,'storage retry');
    await fetch('/qa-reorder');get('apply').click();
    await until(()=>get('albumNote').textContent.includes('其他操作')&&!get('reload').disabled,'stale snapshot');
    get('reload').click();await until(()=>order()==='cba'&&!get('choose').disabled,'fresh order');
    get('choose').click();tile('a').click();get('earlier').click();tile('a').click();
    tile('b').click();get('batch').click();get('apply').click();get('apply').click();
    await until(()=>get('selection').hidden&&!get('choose').disabled,'batch saved');
    assert(order()==='ca'&&await writes()===3,'one apply request after failures');
    get('choose').click();get('all').click();get('batch').click();get('apply').click();
    await until(()=>!get('empty').hidden,'empty after delete all');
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
    assert(!get('sleep')&&!get('stop'),'session controls belong on home');accept=false;
    await navigate('album');tile('new-bwry2bpp').click();get('show').click();
    assert(get('detail').open,'cancel show');
    accept=true;get('show').click();await until(()=>!get('ended').hidden,'show ends session');
    assert(get('album').hidden&&get('ended').textContent.includes('展示'),'session ended');
    const frame=document.createElement('iframe');frame.style.width='100%';document.body.appendChild(frame);
    frame.src='/voice';const field=id=>frame.contentDocument?.getElementById(id);
    await until(()=>field('form')&&!field('form').hidden,'voice form');
    assert(field('form').querySelector('section').contains(field('format'))&&!field('form').querySelector('section').contains(field('audio')),'global settings separated');
    const change=(id,value)=>{field(id).value=value;field(id).dispatchEvent(new Event('change'))};
    assert(field('audioSecret').contains(field('share'))&&field('shareOption').hidden&&!field('chatKey').disabled,'cross-origin services show independent keys');
    const input=(id,value)=>{field(id).value=value;field(id).dispatchEvent(new Event('input'))};
    input('audio',field('chat').value);
    assert(!field('shareOption').hidden&&!field('audioKey').disabled,'same-origin can still use separate keys');
    field('share').click();assert(field('audioKeyField').hidden&&!field('chatKey').disabled,'downstream reuse');
    change('mode','mock');assert(field('chatSecret').hidden&&field('audioSecret').hidden&&field('speechSecret').hidden,'mock hides all keys');
    change('mode','cloud');assert(field('shareOption').hidden&&!field('share').checked,'restored independent keys');
    change('asrProtocol','openai');change('ttsProtocol','openai');
    assert(field('asrModel').required&&!field('ttsFields').hidden,'independent protocol controls');
    field('asrModel').value='whisper-1';field('ttsModel').value='tts-1';field('ttsVoice').value='alloy';
    field('audio').value='https://audio.example.org/v1';change('format','full');
    assert(field('audio').value.endsWith('/v1/audio/transcriptions')&&field('speech').value.endsWith('/v1/audio/speech'),'protocol-specific paths');
    change('format','base');field('audio').value='https://updated.example.org/v1';field('audio').dispatchEvent(new Event('input'));change('format','full');
    assert(field('audio').value==='https://updated.example.org/v1/audio/transcriptions'&&field('speech').value==='https://updated.example.org/v1/audio/speech','new base updates both inherited endpoints');
    field('speech').value='https://speech.example.org/custom/synth?ver=1';field('speech').dispatchEvent(new Event('input'));
    change('format','base');change('format','full');
    assert(!field('speechSecret').hidden&&field('speech').value.includes('?ver=1'),'keep custom URL and isolate keys');
    field('save').click();await until(()=>field('feedback').querySelector('.saved-note'),'voice save');
    input('audio','https://chat.example.org/v1/audio/transcriptions');
    assert(!field('shareOption').hidden&&!field('audioKey').placeholder.includes('已设置'),'new endpoint cannot retain old key');
    field('share').click();input('chatKey','fixture-updated');field('save').click();
    await until(()=>field('share').checked&&field('audioKeyField').hidden&&!field('save').disabled&&!field('chatKey').value,'shared key restored after saving');
    const posted=(await calls()).filter(c=>c.path==='/api/voice/settings'&&c.method==='POST').at(-1).data;
    assert(posted.use_chat_key&&posted.chat_key==='fixture-updated'&&!posted.audio_key,'key submitted only once');
    frame.src='/planner#sync';
    await until(()=>field('sync-panel')&&!field('sync-panel').hidden&&field('notice-seconds').value==='120','reminder duration loaded');
    const options=[...field('notice-seconds').options];
    assert(options.map(o=>+o.value).join()==='10,30,60,120,180,300,600,0','duration choices');
    assert(options.map(o=>o.text).join()==='10 秒,30 秒,1 分钟,2 分钟,3 分钟,5 分钟,10 分钟,不自动收起','duration labels');
    change('notice-seconds','0');field('save-notice').click();
    await until(()=>field('notice-result').textContent.includes('请重试')&&!field('save-notice').disabled,'duration write failure');
    assert(field('notice-seconds').value==='0','retry keeps selected duration');
    for(const seconds of [0,10,30,60,120,180,300,600]){
      change('notice-seconds',String(seconds));field('save-notice').click();
      await until(()=>!field('save-notice').disabled&&field('notice-result').querySelector('.saved-note'),'duration saved');
      await new Promise(resolve=>{frame.addEventListener('load',resolve,{once:true});frame.contentWindow.location.reload()});
      await until(()=>!field('sync-panel').hidden&&field('notice-seconds').value===String(seconds),'duration persisted');
    }
    frame.src='/';await until(()=>field('sleep'),'management menu');
    frame.contentWindow.confirm=()=>false;field('sleep').click();assert(!field('sleep').disabled,'cancel end session');
    frame.contentWindow.confirm=()=>true;field('sleep').click();await until(()=>field('endActions').hidden,'sleep from home');
    assert((await calls()).some(c=>c.path==='/settings'&&c.data.sleep&&c.data.wifi_enabled===false),'end session payload');
    report='PASS album editing, uploads, slideshow, voice protocols, reminder duration and session controls';
  } catch(error){report='FAIL '+error.message+'\n'+error.stack}
  await fetch('/qa-result',{method:'POST',body:report});
  window.webkit?.messageHandlers?.qa?.postMessage(report);
})();
