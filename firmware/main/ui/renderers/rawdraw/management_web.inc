R"WEB(<!doctype html>
<html lang="zh-Hans"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<link rel="icon" href="data:,"><title>NOTE4C 设备管理</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f5f2ea;color:#251f1a;font:16px/1.5 system-ui,sans-serif}
main{max-width:620px;margin:auto;padding:32px 20px}
header{border-bottom:3px solid #251f1a;padding-bottom:18px}h1,h2{font-family:"Songti SC",serif;margin:0;line-height:1.3}h1{font-size:clamp(28px,7vw,40px)}
nav{display:grid;gap:12px;margin:22px 0}a{display:grid;grid-template-columns:1fr auto;align-items:center;gap:4px 12px;padding:16px;background:#fffdf8;color:inherit;border:1px solid #b5aa9d;border-left:5px solid #9f312b;text-decoration:none}
a:focus-visible{outline:3px solid #ae3129}a:last-child{border-left-color:#b78018}a h2{font-size:23px}a small{grid-column:1;color:#5f554b}a span{grid-column:2;grid-row:1/3;font-size:24px}
[hidden]{display:none!important}.session{margin-top:28px;padding-top:18px;border-top:1px solid #b5aa9d}.session button{font:inherit;color:inherit;background:#fffdf8;border:1px solid #a99f90;border-radius:3px;padding:8px 12px;cursor:pointer}.session h2{font-size:20px;margin-bottom:10px}.session p{color:#60584e;font-size:14px}
)WEB"
#include "management_nav_css.inc"
R"WEB(</style><script src="/manage.js"></script></head><body><main>
<header><h1>NOTE4C 设备管理</h1></header>
<nav aria-label="管理功能">
<a href="/gallery"><h2>相册管理</h2><small>上传照片、调整顺序、在墨水屏上展示</small><span aria-hidden="true">→</span></a>
<a href="/planner#tasks"><h2>待办编辑</h2><small>添加事项、设置提醒和勾选完成</small><span aria-hidden="true">→</span></a>
<a href="/planner#calendar"><h2>日历编辑</h2><small>管理全天活动和定时日程</small><span aria-hidden="true">→</span></a>
<a href="/planner#sync"><h2>同步设置</h2><small>选择服务、管理订阅和清理规则</small><span aria-hidden="true">→</span></a>
<a href="/voice"><h2>语音服务</h2><small>配置语音识别、朗读与待办模型</small><span aria-hidden="true">→</span></a>
</nav><section class="session"><h2>结束网页管理</h2><div class="actions" id="endActions"><button id="stop">关闭网页管理</button><button id="sleep">关闭并休眠</button></div><p id="result" role="status"></p></section></main>
<script>
const stop=document.getElementById('stop'),sleep=document.getElementById('sleep'),statusNote=document.getElementById('result');
async function endSession(rest){
 if(stop.disabled||!confirm(rest?'关闭网页管理和 Wi-Fi，让设备休眠？':'结束本次网页管理？'))return;
 stop.disabled=sleep.disabled=true;statusNote.textContent='正在关闭…';
 try{
  const options=rest?{service_enabled:false,wifi_enabled:false,sleep:true}:{service_enabled:false};
  const response=await manageFetch('/settings',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(options)});
  if(!response.ok||!(await response.json()).success)throw Error();
  document.querySelector('nav').hidden=true;document.getElementById('endActions').hidden=true;
  statusNote.textContent=(rest?'设备正在休眠。':'网页管理已关闭。')+'再次管理时，请在设备上重新打开网页管理。';
 }catch(e){statusNote.textContent='未收到设备回执，请核对屏幕状态。';stop.disabled=sleep.disabled=false}
}
stop.onclick=()=>endSession(false);sleep.onclick=()=>endSession(true);
</script></body></html>)WEB"
