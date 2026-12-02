// Node 20+, a Chromium executable, and a disposable browser profile. No device is used.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {createServer} from 'node:http';
import {mkdtemp, readFile, rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';

const source=new URL('../main/ui/renderers/rawdraw/',import.meta.url);
async function embedded(name) {
  const src=await readFile(new URL(name,source),'utf8');
  const parts=[];
  for(const m of src.matchAll(/R"(\w*)\(([\s\S]*?)\)\1"|^#include "([^"]+)"/gm)) {
    parts.push(m[3]?await embedded(m[3]):m[2]);
  }
  return parts.join('');
}
const html=await embedded('gallery_web.inc'), home=await embedded('management_web.inc'), voice=await embedded('voice_web.inc');
const planner=await embedded('planner_web.inc')+await embedded('calendar_editor.inc')+'</main></body></html>';
let noticeSeconds=120, failNotice=true;
let voiceConfig={mock:false,configured:true,audio_base:'https://audio.example.org',chat_base:'https://chat.example.org',chat_model:'chat-test',cache_hours:0,has_audio_key:true,has_chat_key:true};
const serverSource=await readFile(new URL('ap_transfer_server.cc',source),'utf8');
const manage=serverSource.match(/R"JS\(\s*(function manageSaved[\s\S]*?)\)JS"/);
assert.ok(manage,'shared management client');
const suite=await readFile(new URL('gallery_web_flow.js',import.meta.url));
const imageDir=process.env.GALLERY_SAMPLE_DIR;
let photos=['a','b','c'].map((id,i)=>({
  id,title:['窗边的猫','午后咖啡','深空'][i],location:['窗台','咖啡馆','观测记录'][i],
  date:'2026-11-'+(20+i),body:'',width:400,height:300,size:30000,format:'bwry2bpp'
}));
const media=new Map();
for(const p of photos)media.set(p.id,imageDir?await readFile(join(imageDir,p.id+'.bin')):Buffer.alloc(p.size,0x1b));
let failLayout=true, failRead=true, failSave=true, failUpload=true, interval=10;
const calls=[];
let finish;
const result=new Promise(resolve=>{finish=resolve});
const server=createServer(async(req,res)=>{
  try {
    const url=new URL(req.url,'http://localhost'),path=url.pathname,id=url.searchParams.get('id');
    const send=(data,type='application/json',status=200)=>{
      res.writeHead(status,{'Content-Type':type,'Cache-Control':'no-store'});
      res.end(type==='application/json'?JSON.stringify(data):data);
    };
    if(path==='/gallery')return send(html.replace('</head>','<script defer src="/test.js"></script></head>'),'text/html;charset=utf-8');
    if(path==='/')return send(home,'text/html;charset=utf-8');
    if(path==='/voice')return send(voice,'text/html;charset=utf-8');
    if(path==='/planner')return send(planner,'text/html;charset=utf-8');
    if(path==='/manage.js')return send(manage[1],'application/javascript');
    if(path==='/test.js')return send(suite,'application/javascript');
    if(path==='/qa-calls')return send(calls);
    const chunks=[];
    for await(const chunk of req)chunks.push(chunk);
    const body=Buffer.concat(chunks);
    if(path==='/qa-reorder'){photos.reverse();return send({})}
    if(path==='/qa-result'){send({});finish(body.toString());return}
    if(path==='/favicon.ico')return send({},'application/json',404);
    if(req.method!=='GET')assert.equal(req.headers['x-note4c-ui'],'1','same-origin management write');
    const data=req.headers['content-type']==='application/json'?JSON.parse(body):{};
    calls.push({path,method:req.method,id:id||data.id,data});
    if(path==='/api/agenda/settings')return send({calendar:'none',reminder:'none',reminder_days:-1,calendar_days:-1});
    if(path==='/api/tasks'){
      if(req.method==='GET')return send({revision:1,utc_offset:480,epoch:1800000000,fold_cutoff:0,tasks:[],notice_seconds:noticeSeconds});
      assert.equal(data.op,'notice_hold');
      assert.ok(Number.isInteger(data.seconds)&&data.seconds>=0&&data.seconds<=300&&data.seconds%30===0);
      if(failNotice){failNotice=false;return send({error:'未保存，请重试'},'application/json',503)}
      noticeSeconds=data.seconds;return send({success:true});
    }
    if(path==='/api/voice/settings'){
      if(req.method==='GET')return send(voiceConfig);
      assert.equal(data.asr_protocol,'openai');assert.equal(data.tts_protocol,'openai');
      assert.equal(data.asr_model,'whisper-1');assert.equal(data.tts_model,'tts-1');assert.equal(data.tts_voice,'alloy');
      assert.equal(data.tts_url,'https://speech.example.org/custom/synth?ver=1');
      const {audio_key, chat_key, tts_key, ...settings}=data;
      assert.equal(audio_key,'');assert.equal(tts_key,'');
      assert.equal(chat_key,data.use_chat_key?'fixture-updated':'');
      voiceConfig={...voiceConfig,...settings,shared_key:data.use_chat_key};return send({ok:true});
    }
    if(path==='/photos')return send({photos});
    if(path==='/photo'&&req.method==='GET'){
      await delay(id==='a'?180:30);
      return send(media.get(id)||Buffer.alloc(0),'application/octet-stream',media.has(id)?200:404);
    }
    if(path==='/photo/meta'){
      Object.assign(photos.find(p=>p.id===data.id),data);
      return send({success:true});
    }
    if(path==='/photos/layout'){
      if(failLayout){failLayout=false;return send({success:false,error:'storage'},'application/json',503)}
      const current=photos.map(p=>p.id);
      if(JSON.stringify(current)!==JSON.stringify(data.base))
        return send({success:false,error:'album_changed'},'application/json',409);
      assert.ok(data.keep.every(k=>current.includes(k))&&new Set(data.keep).size===data.keep.length);
      for(const id of current)if(!data.keep.includes(id))media.delete(id);
      photos=data.keep.map(k=>photos.find(p=>p.id===k));
      return send({success:true});
    }
    if(path==='/photo'&&req.method==='DELETE'){
      assert.ok(media.delete(id),'duplicate deletion');
      photos=photos.filter(p=>p.id!==id);return send({success:true});
    }
    if(path==='/upload'){
      const format=url.searchParams.get('format');
      assert.equal(body.length,format==='bwry2bpp'?30000:15000);
      if(failUpload){failUpload=false;return send({success:false,error:'保存失败'})}
      const id='new-'+format;
      assert.ok(!media.has(id),'duplicate upload');media.set(id,body);
      photos.push({id,title:id,format,size:body.length});return send({success:true,id});
    }
    if(path==='/photo/show')return send({success:media.has(data.id)});
    if(path==='/settings'){
      if(req.method==='GET'&&failRead){failRead=false;return send({},'application/json',503)}
      if('slideshow_interval' in data){
        if(failSave){failSave=false;return send({success:false})}
        interval=data.slideshow_interval;
      }
      return send({success:true,slideshow_interval:interval});
    }
    send({},'application/json',404);
  } catch(error){res.writeHead(500);res.end();finish('FAIL '+error.stack)}
});
server.listen(0,'127.0.0.1');
await new Promise(resolve=>server.once('listening',resolve));
const url='http://127.0.0.1:'+server.address().port+'/gallery';
const manual=process.argv.includes('--serve');
let browser,profile,timer;
try {
  console.log(url);
  if(!manual){
    profile=await mkdtemp(join(tmpdir(),'note4c-gallery-'));
    browser=spawn(process.env.CHROME||'google-chrome',['--headless','--disable-gpu','--no-first-run',
      '--user-data-dir='+profile,'--window-size=900,840',url],{stdio:'ignore'});
    browser.on('error',e=>finish('FAIL '+e.message));
    browser.on('exit',()=>finish('FAIL browser exited before reporting'));
  }
  timer=setTimeout(()=>finish('FAIL browser timed out'),manual?180000:65000);
  const report=await result;console.log(report);assert.ok(report.startsWith('PASS'),report);
} finally {
  clearTimeout(timer);
  if(browser&&browser.exitCode===null&&browser.pid){
    const exit=new Promise(resolve=>browser.once('exit',resolve));browser.kill();await exit;
  }
  server.closeAllConnections();server.close();
  if(profile)await rm(profile,{force:true,recursive:true,maxRetries:8,retryDelay:100});
}
