import express from 'express';
import cors from 'cors';
import {createServer} from 'node:http';
import {DatabaseSync} from 'node:sqlite';
import {Server} from 'socket.io';
import mqtt from 'mqtt';

const env = process.env;
const base = env.MQTT_BASE || 'huce/hung/tram-84d971cb68';
const origins = (env.CORS_ORIGIN || 'http://localhost:5173').split(',').map(x=>x.trim());
const app = express();
app.use(cors({origin:origins}),express.json({limit:'4kb'}));
const server = createServer(app);
const io = new Server(server,{cors:{origin:origins}});
const db = new DatabaseSync(env.DB_PATH || 'station.db');
db.exec(`PRAGMA journal_mode=WAL;
CREATE TABLE IF NOT EXISTS samples(ts INTEGER,t REAL,h REAL);
CREATE INDEX IF NOT EXISTS sample_time ON samples(ts);
CREATE TABLE IF NOT EXISTS events(ts INTEGER,led INTEGER);
CREATE INDEX IF NOT EXISTS event_time ON events(ts);
CREATE TABLE IF NOT EXISTS config(id INTEGER PRIMARY KEY,auto INTEGER,low REAL,high REAL);
INSERT OR IGNORE INTO config VALUES(1,0,26,30);`);
let config = db.prepare('SELECT auto,low,high FROM config WHERE id=1').get();
let lastSeen=0, present=false, latest=null, led=null, pending=null;
let lastRecorded=db.prepare('SELECT led FROM events ORDER BY rowid DESC LIMIT 1').get()?.led;
const broker=mqtt.connect(env.MQTT_URL || 'mqtt://broker.hivemq.com');
function snapshot(){
  const online=broker.connected && present && Date.now()-lastSeen<16000;
  return {broker:broker.connected,online,latest:online?latest:null,led:online && latest?.i2c?led:null,pending:online?pending:null,config};
}
function broadcast(){io.emit('state',snapshot());}
function command(target){
  if (!snapshot().online || !latest?.i2c || pending || led===target) return;
  pending={target,at:Date.now()};
  broker.publish(base+'/cmd',String(target),{retain:false,qos:0});
}
function automation(){
  if (!config.auto || latest?.dht!=='ok') return;
  if(latest.temperature>=config.high) command(1);
  else if(latest.temperature<=config.low) command(0);
}
function confirmLed(value){
  led=value;
  if(value===null) return;
  if(value!==lastRecorded){
    db.prepare('INSERT INTO events VALUES(?,?)').run(Date.now(),value);
    lastRecorded=value;
  }
  if(pending?.target===value) pending=null;
}
function reset(){latest=null;led=null;pending=null;lastSeen=0;}
broker.on('connect',()=>broker.subscribe(['presence','led','telemetry'].map(t=>base+'/'+t),{qos:1}));
broker.on('close',()=>{present=false;reset();broadcast();});
broker.on('error',err=>console.error('MQTT',err.message));
broker.on('message',(topic,bytes,packet)=>{
  const body=bytes.toString();
  if(topic===base+'/presence'){
    if(!['online','offline'].includes(body)) return;
    present=body==='online';
    reset();
  }else if(topic===base+'/led'){
    if(!present || packet.retain || !['0','1','null'].includes(body)) return;
    confirmLed(JSON.parse(body));
  }else if(topic===base+'/telemetry'){
    if(packet.retain || !present) return;
    let x;
    try{x=JSON.parse(body);}catch{return;}
    if(typeof x?.i2c!=='boolean'|| !['offline','ok','waiting','error'].includes(x.dht) || ![null,0,1].includes(x.led)) return;
    if(x.dht==='ok' && (!x.i2c || !Number.isFinite(x.temperature)||x.temperature<0||x.temperature>50||!Number.isFinite(x.humidity)||x.humidity<0||x.humidity>100)) return;
    lastSeen=Date.now();
    latest={...x,ts:lastSeen};
    confirmLed(x.i2c?x.led:null);
    if(!x.i2c) pending=null;
    if(x.dht==='ok') db.prepare('INSERT INTO samples VALUES(?,?,?)').run(lastSeen,x.temperature,x.humidity);
    automation();
  }
  broadcast();
});
setInterval(()=>{if(pending && Date.now()-pending.at>8000) pending=null;broadcast();},2000);
io.on('connection',s=>s.emit('state',snapshot()));
app.get('/api/state',(req,res)=>res.json(snapshot()));
app.get('/api/history',(req,res)=>{
  const hours=Number(req.query.hours||1);
  if(![1,6,24].includes(hours)) return res.status(400).json({error:'Khung giờ không hợp lệ'});
  const since=Date.now()-hours*3600000;
  const samples=db.prepare('SELECT ts,t,h FROM samples WHERE ts>=? ORDER BY ts').all(since);
  const stats=db.prepare('SELECT count(*) n,min(t) min,max(t) max,avg(t) avg FROM samples WHERE ts>=?').get(since);
  const events=db.prepare('SELECT ts,led FROM events WHERE ts>=? ORDER BY ts DESC').all(since);
  res.json({samples,stats,events});
});
app.use('/api',(req,res,next)=>{
  if(!env.CONTROL_TOKEN || req.get('authorization')!=='Bearer '+env.CONTROL_TOKEN)
    return res.status(403).json({error:'Nhập đúng khóa điều khiển'});
  next();
});
app.post('/api/led',(req,res)=>{
  const target=req.body?.led;
  if(![0,1].includes(target)) return res.status(400).json({error:'Lệnh sai'});
  if(!snapshot().online || !latest?.i2c || config.auto || pending)
    return res.status(409).json({error:'Kiểm tra kết nối, chế độ tự động và lệnh đang chờ'});
  command(target);broadcast();res.json(snapshot());
});
app.post('/api/config',(req,res)=>{
  const {auto,low,high}=req.body||{};
  if(![0,1].includes(auto)|| !Number.isFinite(low)||!Number.isFinite(high)||low<0||high>50||low>=high)
    return res.status(400).json({error:'Cần 0 ≤ ngưỡng thấp < ngưỡng cao ≤ 50'});
  db.prepare('UPDATE config SET auto=?,low=?,high=? WHERE id=1').run(auto,low,high);
  config={auto,low,high};automation();broadcast();res.json(snapshot());
});
server.listen(Number(env.PORT||3000),'0.0.0.0');
