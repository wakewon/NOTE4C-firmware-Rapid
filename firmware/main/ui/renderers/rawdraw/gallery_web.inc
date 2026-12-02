R"HTML(<!doctype html>
<html lang="zh-Hans"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<link rel="icon" href="data:,"><title>NOTE4C 相册管理</title><script src="/manage.js"></script>
<style>
*{box-sizing:border-box}[hidden]{display:none!important}
body{margin:0;background:#f5f2ea;color:#251f1a;font:16px/1.5 system-ui,sans-serif}
main{max-width:880px;margin:auto;padding:24px clamp(14px,4vw,30px) 48px}
h2,h3{margin:0;font:600 23px/1.35 "Songti SC","Noto Serif CJK SC",serif}h3{font-size:19px}
p{margin:6px 0}.hint,.caption small{color:#655c51;font-size:14px}
button,select,input,textarea{font:inherit;color:inherit}
button,select{min-height:42px;padding:8px 14px;background:#fffdf8;border:1px solid #ad9f90;border-radius:4px;cursor:pointer}
button:enabled:hover,.tabs a:hover{border-color:#766552;background:#ede7db}
button.primary{background:#9d3028;color:white;border-color:#9d3028;font-weight:650}
button.primary:enabled:hover{background:#7d241f}button.danger{color:#922e26}
button:disabled,select:disabled{opacity:.5;cursor:default}:focus-visible{outline:3px solid #a7332b;outline-offset:2px}
.toolbar{display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:10px;margin:0 0 12px}
.album-tools{margin:16px 0;padding:clamp(14px,2.5vw,20px);background:#fffdf8;border:1px solid #d2cabd}.album-tools .toolbar{margin:0}.album-tools .selection{margin:14px 0 0;border-top:1px solid #d2cabd;padding:12px 0 0}.toolbar h2{display:flex;align-items:baseline;gap:10px}.count{font:500 14px/1.4 system-ui,sans-serif;color:#655c51}
.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px}
.tile{display:block;width:100%;text-align:left;padding:0;position:relative;overflow:hidden;border:1px solid #c3b7a8;border-radius:5px}
.tile[aria-pressed=true]{box-shadow:inset 0 0 0 2px #9d3028;border-color:#9d3028}
.tile[aria-pressed]::after{content:"";position:absolute;top:8px;right:8px;width:22px;height:22px;background:white;border:2px solid #746759;border-radius:50%;text-align:center;font:bold 16px/22px system-ui}
.tile[aria-pressed=true]::after{content:"✓";color:white;background:#9d3028;border-color:#9d3028}
.frame{position:relative;display:grid;place-items:center;aspect-ratio:4/3;background:#e9e4da;color:#61584c;text-align:center;overflow:hidden}
.frame canvas{display:block;width:100%;height:auto}.frame small{position:absolute;padding:8px}
.caption{display:block;padding:8px 11px 10px}.caption strong,.caption small{display:block;overflow:hidden;white-space:nowrap;text-overflow:ellipsis}
.grip{display:none;position:absolute;top:4px;left:4px;z-index:1;align-items:center;justify-content:center;width:44px;height:44px;background:#fffdf8;color:#302c25;border:1px solid #b5aa99;border-radius:4px;font-size:24px;line-height:1;cursor:grab;touch-action:none;user-select:none}
.tile[aria-pressed] .grip{display:flex}.tile.drop{outline:3px solid #9d3028;outline-offset:1px}.tile.dragging{opacity:.6}
#settings{max-width:720px}
.selection .hint{margin:0 0 10px}
.note{overflow-wrap:anywhere;color:#87322a;font-size:14px}.note:not(:empty){margin-block:10px}
.box{padding:clamp(14px,3vw,22px);border:1px solid #c6bcaf;background:#fffdf8;border-radius:5px}
.box+.box{margin-top:16px}.empty{text-align:center;padding:38px 16px}.empty a,#viewSaved{display:inline-flex;align-items:center;min-height:42px;color:#902d25;text-underline-offset:3px}
.upload{display:grid;grid-template-columns:minmax(0,1.15fr) minmax(0,1fr);gap:20px;align-items:center}
.upload .frame,dialog .frame{border:1px solid #c6bcaf;border-radius:3px}
label{display:block;font-size:14px;font-weight:650}label select,label input,label textarea{display:block;width:100%;margin-top:5px;min-width:0}
select,input,textarea{max-width:100%;border:1px solid #b5a99b;background:white;border-radius:4px;padding:8px 10px}
input[type=file]{width:100%;padding:6px;cursor:pointer;font-size:14px}input::file-selector-button{font:inherit;margin-right:8px;padding:5px 8px}
.fields{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px}.wide{grid-column:1/-1}
.upload label+label{margin-top:14px}.rotate{max-width:19rem;margin:14px 0}
dialog{width:min(560px,calc(100% - 24px));max-height:90vh;max-height:90dvh;overflow:auto;overscroll-behavior:contain;color:inherit;background:#fffdf8;border:1px solid #958572;border-radius:7px;padding:clamp(14px,3vw,22px)}
dialog::backdrop{background:#201c16aa}dialog .frame{max-width:310px;margin:0 auto 15px}dialog form{margin:0}dialog .actions{margin-top:12px}
.divider{border-top:1px solid #cec4b6;margin-top:16px;padding-top:12px}
@media(max-width:660px){.grid{grid-template-columns:repeat(2,minmax(0,1fr));gap:10px}.upload{grid-template-columns:minmax(0,1fr);gap:14px}}
@media(max-width:380px){.toolbar{gap:6px}.toolbar button{padding-inline:10px}.fields{grid-template-columns:1fr}}
)HTML"
#include "management_nav_css.inc"
R"HTML(</style></head><body><main>
<header class="manage-header"><a class="manage-home" href="/">设备管理</a><h1>相册管理</h1></header>
<nav class="tabs" aria-label="相册导航"><a href="#album">设备相册</a><a href="#upload">上传图片</a><a href="#settings">轮播设置</a></nav>
<div class="box" id="ended" role="status" hidden></div>
<section id="album"><div class="album-tools">
<div class="toolbar"><h2>照片 <span class="count" id="count"></span></h2><div class="actions"><button id="reload">刷新</button><button id="choose" aria-expanded="false" disabled>编辑相册</button></div></div>
<div class="selection" id="selection" hidden><p class="hint">拖动照片左上角的手柄调整轮播顺序，也可选中多张一起移动。</p><div class="actions"><span id="selectedCount" role="status"></span><button id="all">全选</button><button id="earlier">前移</button><button id="later">后移</button><button class="danger" id="batch">移除所选</button></div><div class="action-row"><button class="primary" id="apply">应用到设备</button><button id="undo">撤销上一步</button><span class="hint" id="changes" role="status"></span></div></div>
<div class="note" id="albumNote" role="status"></div></div>
<div class="box empty" id="empty" hidden><h3>相册还是空的</h3><a href="#upload">上传第一张图片</a></div>
<div class="grid" id="photos"></div></section>
<section id="upload" hidden><div class="box upload">
<div class="frame"><small id="previewHint" role="status">墨水屏预览 · 400 × 300</small><canvas id="preview" aria-label="待上传图片的墨水屏效果" role="img" width="400" height="300" hidden></canvas></div>
<div><label>源图片<input id="file" type="file" accept="image/*"></label>
<label>屏幕配色<select id="format"><option value="bwry2bpp">四色 · 黑白红黄</option><option value="1bpp">黑白</option></select></label>
<p class="hint" id="fit"></p><div class="action-row"><button class="primary" id="send" disabled>保存到设备</button></div>
<div class="note" id="uploadNote" role="status"></div><a id="viewSaved" href="#album" hidden>查看设备相册</a></div></div></section>
<section id="settings" hidden><div class="manage-card"><h2>图片轮播</h2><p class="hint">设备显示相册大图时，按此间隔切换到下一张。</p>
<label class="rotate">切换间隔<select id="interval" disabled><option value="0">关闭轮播</option><option value="5">5 分钟</option><option value="10">10 分钟</option><option value="30">30 分钟</option></select></label>
<div class="actions"><button class="primary" id="saveInterval" disabled>保存设置</button><button id="retrySettings" hidden>重新读取</button></div><div class="note" id="settingsNote" role="status"></div></div>
</section>
</main>
<dialog id="detail" aria-labelledby="detailTitle"><div class="toolbar"><h2 id="detailTitle">照片详情</h2><button id="close" autofocus>关闭</button></div>
<div class="frame"><small id="bigHint">正在读取预览…</small><canvas id="big" aria-label="设备保存的照片" role="img" width="400" height="300" hidden></canvas></div>
<form id="meta"><div class="fields"><label class="wide">标题<input name="title"></label><label>日期<input name="date" placeholder="年-月-日"></label><label>地点<input name="location"></label>
<label class="wide">说明<textarea name="body" rows="2"></textarea></label></div>
<div class="actions"><button class="primary" id="saveMeta">保存资料</button></div></form>
<div class="note" id="detailNote" role="status"></div>
<div class="divider actions"><button id="show">在设备上展示</button><button class="danger" id="remove">删除照片</button></div></dialog>
<script id="bwryCore">
)HTML"
#include "bwry09k_web.inc"
R"HTML(</script><script>
)HTML"
#include "gallery_pixels.inc"
#include "gallery_controls.inc"
R"HTML(</script></body></html>)HTML"
