// Makes the sounds in assets/sounds: node tools/make_sounds.mjs <folder>. The music is turned into .ogg with
// ffmpeg -i calm.wav -c:a libvorbis -q:a 3 calm.ogg
import fs from 'fs';
const R=48000, out=process.argv[2];
let seed=7; const rnd=()=>{seed=(seed*1664525+1013904223)>>>0;return seed/2147483648-1};
const wav=(name,ch,peak)=>{const n=ch[0].length,b=Buffer.alloc(44+n*ch.length*2);let m=0;for(const c of ch)for(const v of c)m=Math.max(m,Math.abs(v));
 b.write('RIFF',0);b.writeUInt32LE(b.length-8,4);b.write('WAVEfmt ',8);b.writeUInt32LE(16,16);b.writeUInt16LE(1,20);b.writeUInt16LE(ch.length,22);b.writeUInt32LE(R,24);b.writeUInt32LE(R*ch.length*2,28);b.writeUInt16LE(ch.length*2,32);b.writeUInt16LE(16,34);b.write('data',36);b.writeUInt32LE(n*ch.length*2,40);
 for(let i=0;i<n;i++)ch.forEach((c,k)=>b.writeInt16LE(Math.round(c[i]/m*peak*32767),44+(i*ch.length+k)*2));fs.writeFileSync(out+'/'+name,b)};
const T=2*Math.PI, make=(s,f)=>Float64Array.from({length:Math.round(s*R)},(_,i)=>f(i/R,i));
const end=(t,s,f=0.01)=>Math.min(1,(s-t)/f);
{let a=0,b=0;wav('footstep.wav',[make(0.16,t=>{a+=(rnd()-a)*0.10;b+=(rnd()-b)*0.5;return (Math.sin(T*(95-150*t)*t)*0.7*Math.exp(-t*45)+a*2.2*Math.exp(-t*38)+b*0.12*Math.exp(-t*60))*Math.min(1,t/0.002)*end(t,0.16)})],0.6)}
{let a=0;wav('knock.wav',[make(0.4,t=>{a+=(rnd()-a)*0.35;return (Math.sin(T*170*t)*Math.exp(-t*22)+0.55*Math.sin(T*391*t)*Math.exp(-t*34)+0.3*Math.sin(T*742*t)*Math.exp(-t*50)+a*0.8*Math.exp(-t*110))*Math.min(1,t/0.001)*end(t,0.4,0.05)})],0.8)}
{const s=1.4;wav('chime.wav',[make(s,t=>{let v=0;for(const [f,at] of [[880,0],[1318.5,0.09]]){const u=t-at;if(u>0)for(const [m,g,d] of [[1,1,4],[2.76,0.35,8],[5.4,0.15,14]])v+=g*Math.sin(T*f*m*u)*Math.exp(-u*d)*Math.min(1,u/0.002)}return v*end(t,s,0.1)})],0.6)}
{ // 24 s, exactly periodic: notes that ring over the end go on at the start
 const bar=6,len=4*bar*R,l=new Float64Array(len),r=new Float64Array(len);
 const chords=[[110,220,261.63,329.63,392],[87.31,174.61,220,261.63,329.63],[130.81,196,261.63,329.63,392],[98,196,246.94,293.66,440]];
 const note=(at,f,g,dur,pan,attack,decay)=>{for(let i=0;i<dur*R;i++){const t=i/R,e=Math.min(1,t/attack)*Math.exp(-t*decay)*Math.min(1,(dur-t)/0.8);const v=g*e*(Math.sin(T*f*t)+0.25*Math.sin(T*2*f*t)+0.3*Math.sin(T*f*1.003*t));const k=(Math.round(at*R)+i)%len;l[k]+=v*(1-pan);r[k]+=v*pan}};
 chords.forEach((c,b)=>{c.forEach((f,i)=>note(b*bar,f,i?0.10:0.22,bar+1.5,0.3+0.1*i,1.4,0.05));[1,3,2,4,3,2].forEach((k,i)=>note(b*bar+i,c[k]*2,0.16,3,0.3+0.08*i,0.01,1.8))});
 wav('calm.wav',[l,r],0.5)}
