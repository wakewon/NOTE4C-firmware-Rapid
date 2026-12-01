R"JS(
const previewPalette=[[70,64,69],[255,255,255],[255,233,30],[199,75,75]];
function paintPixels(bytes,canvas,fourColor) {
  const ctx=canvas.getContext('2d'), image=ctx.createImageData(W,H);
  for(let pixel=0;pixel<W*H;pixel++) {
    const offset=pixel*4;
    if(fourColor) {
      const code=(bytes[pixel>>2]>>(6-2*(pixel&3)))&3;
      const [red,green,blue]=previewPalette[code];
      image.data[offset]=red;image.data[offset+1]=green;image.data[offset+2]=blue;
    } else {
      const shade=(bytes[pixel>>3]&(1<<(7-(pixel&7))))?255:0;
      image.data[offset]=image.data[offset+1]=image.data[offset+2]=shade;
    }
    image.data[offset+3]=255;
  }
  ctx.putImageData(image,0,0);
}
async function fitImage(file,cover) {
  const url=URL.createObjectURL(file);
  try {
    const img=new Image();
    await new Promise((resolve,reject)=>{img.onload=resolve;img.onerror=reject;img.src=url});
    const canvas=document.createElement('canvas');canvas.width=W;canvas.height=H;
    const ctx=canvas.getContext('2d',{willReadFrequently:true});
    ctx.fillStyle='#fff';ctx.fillRect(0,0,W,H);
    const scale=(cover?Math.max:Math.min)(W/img.width,H/img.height);
    const w=Math.round(img.width*scale),h=Math.round(img.height*scale);
    ctx.drawImage(img,(W-w)/2,(H-h)/2,w,h);
    return ctx.getImageData(0,0,W,H).data;
  } finally {URL.revokeObjectURL(url)}
}
async function convert09k(data,onProgress){
  if(typeof Worker!=='undefined'){
    let worker,url;
    try{
      const core=document.getElementById('bwryCore').textContent;
      const source=core+"\nonmessage=e=>{try{const out=Bwry09k.rgbaToBwry2bpp(e.data,400,300,{onProgress:stage=>postMessage({stage})});postMessage({out:out.buffer},[out.buffer])}catch(error){postMessage({error:String(error)})}}";
      url=URL.createObjectURL(new Blob([source],{type:'text/javascript'}));
      worker=new Worker(url);
      return await new Promise((resolve,reject)=>{
        worker.onmessage=e=>{
          if(e.data.stage){onProgress(e.data.stage);return}
          if(e.data.error)reject(Error(e.data.error));else resolve(new Uint8Array(e.data.out));
        };
        worker.onerror=e=>reject(e.error||Error(e.message));
        worker.postMessage(data); // retain the original for restricted browsers
      });
    }catch(error){onProgress('兼容模式')}
    finally{if(worker)worker.terminate();if(url)URL.revokeObjectURL(url)}
  }
  return Bwry09k.rgbaToBwry2bpp(data,W,H,{onProgress});
}
async function convert(file,mode,onProgress) {
  const fourColor=mode==='bwry2bpp';
  const data=await fitImage(file,fourColor);
  if(fourColor)return convert09k(data,onProgress);
  const gray=new Int16Array(W*H);
  for(let p=0;p<gray.length;p++) {
    const offset=p*4;
    gray[p]=(data[offset]*30+data[offset+1]*59+data[offset+2]*11)/100;
  }
  const out=new Uint8Array(W*H/8);
  for(let y=0;y<H;y++)for(let x=0;x<W;x++) {
    const p=y*W+x, value=Math.max(0,Math.min(255,gray[p]));
    const level=value>128?255:0, error=value-level;
    if(level)out[p>>3]|=1<<(7-(p&7));
    if(x+1<W)gray[p+1]+=error*7/16;
    if(y+1<H) {
      if(x>0)gray[p+W-1]+=error*3/16;
      gray[p+W]+=error*5/16;
      if(x+1<W)gray[p+W+1]+=error/16;
    }
  }
  return out;
}
)JS"
