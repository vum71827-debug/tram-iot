const $=id=>document.getElementById(id);
const api=window.API_URL.replace(/\/$/,'');
let state,connected=false,dirty=false,historyVersion=0;
const fmt=x=>Number.isFinite(x)?x.toLocaleString('vi-VN',{maximumFractionDigits:1}):'—';
function draw(){
 const online=connected&&state?.online, x=online?state.latest:null;
 $('link').textContent=!connected?'Mất kết nối backend':!state?.broker?'Backend đang kết nối MQTT':!online?'ESP offline hoặc đang chờ bản tin':x?.i2c?'ESP online · Uno đã kết nối':'ESP online · mất kết nối Uno';
 $('temp').textContent=fmt(x?.temperature);$('hum').textContent=fmt(x?.humidity);
 const led=x?.i2c?state.led:null;
 $('lamp').textContent=(led===1?'Đang bật':led===0?'Đang tắt':'Chưa có phản hồi Uno')+(state?.pending?' · Chờ Uno xác nhận':'')+(state?.config.auto?' · Tự động':'');
 const locked=!x?.i2c||state?.config.auto||state?.pending;
 $('on').disabled=locked||led===1;$('off').disabled=locked||led===0;
 if(state&&!dirty){$('auto').checked=!!state.config.auto;$('low').value=state.config.low;$('high').value=state.config.high;}
}
async function post(path,body){
 try{const r=await fetch(api+'/api/'+path,{method:'POST',headers:{'Content-Type':'application/json',Authorization:'Bearer '+$('token').value},body:JSON.stringify(body)});
 const data=await r.json();if(!r.ok)throw Error(data.error);state=data;draw();$('notice').textContent=path==='config'?'Đã lưu cấu hình':'Đã tiếp nhận yêu cầu';return true;
 }catch(e){$('notice').textContent=e.message;return false;}
}
$('on').onclick=()=>post('led',{led:1});$('off').onclick=()=>post('led',{led:0});
for(const id of ['auto','low','high'])$(id).oninput=()=>dirty=true;
$('save').onclick=async()=>{if(await post('config',{auto:+$('auto').checked,low:$('low').valueAsNumber,high:$('high').valueAsNumber}))dirty=false;};
function plot(samples,hours){
 const ctx=$('chart').getContext('2d'),end=Date.now(),start=end-hours*3600000;
 ctx.clearRect(0,0,860,245);if(!samples.length){ctx.fillText('Chưa có mẫu trong khoảng này',30,80);return;}
 const min=Math.floor(Math.min(...samples.map(p=>p.t))),max=Math.max(min+1,Math.ceil(Math.max(...samples.map(p=>p.t))));
 ctx.font='16px sans-serif';ctx.fillStyle='#284d40';ctx.fillText(max+'°',0,20);ctx.fillText(min+'°',0,202);
 ctx.fillText(new Date(start).toLocaleTimeString(),40,235);ctx.fillText(new Date(end).toLocaleTimeString(),750,235);
 ctx.beginPath();ctx.strokeStyle='#168464';ctx.lineWidth=2;
 let prev=0;for(const p of samples){const x=42+790*(p.ts-start)/(end-start),y=200-180*(p.t-min)/(max-min);if(p.ts-prev>16000)ctx.moveTo(x,y);else ctx.lineTo(x,y);ctx.fillRect(x,y,2,2);prev=p.ts;}ctx.stroke();
}
async function history(){
 const version=++historyVersion,hours=Number($('hours').value);
 try{const r=await fetch(api+'/api/history?hours='+hours);if(!r.ok)throw Error('Lỗi tải lịch sử');
 const d=await r.json();if(version!==historyVersion)return;
 $('stats').textContent='Thấp nhất '+fmt(d.stats.min)+' °C · Cao nhất '+fmt(d.stats.max)+' °C · Trung bình '+fmt(d.stats.avg)+' °C · '+d.stats.n+' mẫu';
 plot(d.samples,hours);$('events').replaceChildren();
 for(const e of d.events){const row=$('events').insertRow();row.insertCell().textContent=new Date(e.ts).toLocaleString('vi-VN');row.insertCell().textContent=e.led?'Bật':'Tắt';}
 }catch(e){$('notice').textContent=e.message;}
}
for(const b of document.querySelectorAll('[data-tab]'))b.onclick=()=>{for(const n of document.querySelectorAll('[data-tab]')){const active=n===b;n.classList.toggle('active',active);$(n.dataset.tab).hidden=!active;}if(b.dataset.tab==='analytics')history();};
$('hours').onchange=history;setInterval(()=>{if(!$('analytics').hidden)history();},15000);
const script=document.createElement('script');script.src=api+'/socket.io/socket.io.js';
script.onload=()=>{const socket=io(api);socket.on('state',s=>{connected=true;state=s;draw();});socket.on('disconnect',()=>{connected=false;draw();});socket.on('connect_error',()=>{connected=false;draw();});};
script.onerror=()=>{draw();$('notice').textContent='Kiểm tra địa chỉ backend trong config.js rồi tải lại trang.';};document.head.append(script);
