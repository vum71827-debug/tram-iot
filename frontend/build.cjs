const fs=require('node:fs');
const url=new URL(process.env.API_URL || 'http://localhost:3000');
if(process.env.VERCEL && url.protocol!=='https:')throw Error('Set API_URL to the HTTPS Render backend');
fs.mkdirSync('dist',{recursive:true});
for(const f of ['index.html','app.js'])fs.copyFileSync(f,'dist/'+f);
fs.writeFileSync('dist/config.js','window.API_URL = '+JSON.stringify(url.origin)+';');
