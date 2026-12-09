const $=id=>document.getElementById(id);
let cfg=null, graph=null, state='idle', isLocal=false, take=null, view='meters', busy=false;
let elapsed=0,last=0,confirmed=0,blocks=0,seq=0,queue=Promise.resolve(), problem=null, finishAck=null;
let canvas=$('scope'),paint=canvas.getContext('2d'),lastBand=0,ending=false;
const desktopShell=window.__NTK_RECORDER_DESKTOP__===true;
const nativeAction=action=>location.assign(new URL('__desktop/'+action,location.href).href);
if(desktopShell)document.documentElement.dataset.recorderDesktop='true';
const loopback=['127.0.0.1','localhost'].includes(location.hostname);
const showing=s=>state===s;
const roles=['Lead mic','Translator','Backing vocals','Drums','Instruments'];
const musicPresets={'Voice Priority':[0,-12,-9,-12,-10],'Voice Only':[0,-12,-9,-60,-60],'Instrumental Only':[-60,-60,-60,0,0],'Lead Only':[0,-60,-60,-60,-60],'Lead + Backing':[0,-60,-4,-12,-10]};
const layouts=['auto','phone','tablet','desktop'];
const formats={wav:'WAV',mp3:'MP3',aac:'AAC (.m4a)',ogg:'OGG (Vorbis)',flac:'FLAC'};
let mix=musicPresets['Voice Priority'].slice(), muted=Array(5).fill(false), selectedMix='Voice Priority', mixDemo=false;
let peakHold=0,peakAt=0,levelSmooth=0,prevFrame=0,tabBeforeMini='recording';
let currentPage='recording';
function activate(id,focus=false){
 if(!['recording','inputs','mixer','cleanup','visuals','settings'].includes(id))return;
 currentPage=id;
 document.querySelectorAll('main .page').forEach(e=>e.hidden=e.id!==id);
 document.querySelectorAll('[data-page]').forEach(b=>{if(b.dataset.page===id)b.setAttribute('aria-current','page');else b.removeAttribute('aria-current')});
 const scope=document.querySelector('.scope');
 if(id==='visuals')$('visualScope').append(scope);
 else if(id==='recording')$('recording').querySelector('.level').before(scope);
 if(focus){const h=$(id).querySelector('h1');h.tabIndex=-1;h.focus({preventScroll:true});}
}
let floating=null,openingMini=false,miniPosition=null,dragging=null;
const minEdge=6;
function clampMini(x,y,w,h,ww,hh){
 return {x:Math.round(Math.min(Math.max(minEdge,ww-w-minEdge),Math.max(minEdge,x))),y:Math.round(Math.min(Math.max(minEdge,hh-h-minEdge),Math.max(minEdge,y)))};
}
function positionMini(position=miniPosition){
 const el=$('shell');
 if(!el.classList.contains('is-mini'))return;
 const r=el.getBoundingClientRect();
 const {x,y}=clampMini(position?.x??window.innerWidth-r.width-minEdge,position?.y??minEdge,r.width,r.height,window.innerWidth,window.innerHeight);
 miniPosition={x,y};el.style.left=x+'px';el.style.top=y+'px';
}
function closeInline(){
 const el=$('shell');el.classList.remove('is-mini');el.style.removeProperty('left');el.style.removeProperty('top');
 el.removeAttribute('data-mini-mode');dragging=null;
 if(desktopShell)nativeAction('restore');
 activate(tabBeforeMini);(tabBeforeMini==='recording'?$('mini'):$('miniNav')).focus();
}
function openInline(){
 tabBeforeMini=currentPage;activate('recording');
 $('shell').classList.add('is-mini');$('shell').dataset.miniMode=desktopShell?'native':'inline';positionMini();$('miniDrag').focus();
 if(desktopShell)nativeAction('mini');
}
function attachFloating(win){
 const doc=win.document;
 doc.title='NTK Recorder · Mini mode';
 doc.documentElement.lang='en';
 const link=doc.createElement('link');link.rel='stylesheet';link.href=new URL('./style.css?v=3',location.href).href;doc.head.append(link);
 doc.body.classList.add('floating-mini');
 const add=(parent,tag,cls,txt)=>{
  const el=doc.createElement(tag);if(cls)el.className=cls;if(txt)el.textContent=txt;parent.append(el);return el;
 };
 const card=add(doc.body,'main','float-card');
 const head=add(card,'header','row float-top');
 add(head,'strong','','NTK Recorder');
 const back=add(head,'button','ghost','Expand');back.type='button';
 back.onclick=()=>{window.focus();win.close()};
 const transport=add(card,'div','row float-transport');
 const readout=add(transport,'div','float-readout');
 const mode=add(readout,'div','eyebrow','Standby');
 const timer=add(readout,'output','float-time','00:00.0');
 const ctrls=add(transport,'div','buttons');
 const pause=add(ctrls,'button','ghost','Pause');pause.type='button';pause.onclick=()=>$('pause').click();
 const record=add(ctrls,'button','record','Record');record.type='button';record.onclick=()=>$('record').click();
 const met=add(card,'div','level');add(met,'span','','LEVEL');const track=add(met,'div','float-track');const bar=add(track,'div','float-fill');const db=add(met,'output','float-db','−∞ dB');
 const status=add(card,'p','float-status');status.setAttribute('role','status');
 win.addEventListener('pagehide',()=>{
  if(floating?.win===win){floating=null;$('shell').removeAttribute('data-mini-mode');$('mini').textContent='↘ Mini mode';}
 },{once:true});
 floating={win,mode,timer,pause,record,bar,db,status,prev:0};
 $('shell').dataset.miniMode='window';$('mini').textContent='↘ Mini mode is open';
 const sync=()=>{
  if(floating?.win!==win||win.closed)return;
  refreshFloating(performance.now());
  win.requestAnimationFrame(sync);
 };
 sync();
}
function refreshFloating(t){
 const f=floating;
 if(!f||t-f.prev<65)return;f.prev=t;
 f.mode.textContent=$('miniState').textContent;
 f.timer.value=showing('recording')?format(elapsed+(t-last)/1000):showing('demo')?format((t-last)/1000):$('timer').value;
 f.pause.textContent=$('pause').textContent;f.pause.disabled=$('pause').disabled;
 f.record.textContent=$('record').querySelector('span').textContent;f.record.disabled=$('record').disabled;
 if(document.hidden&&graph){
  refreshInputLevel();
 }
 f.bar.style.width=$('level').style.width;f.db.value=$('db').value;
 const next=$('status').textContent;if(f.status.textContent!==next)f.status.textContent=next;
}
async function openMini(){
 if(desktopShell){if(!$('shell').classList.contains('is-mini'))openInline();return;}
 if(floating&&!floating.win.closed){floating.win.focus();return}
 if(openingMini||$('shell').classList.contains('is-mini'))return;
 openingMini=true;
 let win;
 try{
  if(!window.documentPictureInPicture)throw Error('In-page mode');
  win=await window.documentPictureInPicture.requestWindow({width:380,height:158});
  attachFloating(win);
 }catch{try{win?.close()}catch{}openInline()}
 finally{openingMini=false}
}
const miniHandle=$('miniDrag'),shell=$('shell');
miniHandle.addEventListener('pointerdown',e=>{
 if(e.button!==0||!e.isPrimary)return;
 if(desktopShell){e.preventDefault();nativeAction('drag');return;}
 const r=shell.getBoundingClientRect();
 dragging={id:e.pointerId,dx:e.clientX-r.left,dy:e.clientY-r.top};
 miniHandle.setPointerCapture(e.pointerId);
});
miniHandle.addEventListener('pointermove',e=>{
 if(dragging?.id===e.pointerId)positionMini({x:e.clientX-dragging.dx,y:e.clientY-dragging.dy});
});
for(const k of ['pointerup','pointercancel','lostpointercapture'])miniHandle.addEventListener(k,e=>{
 if(dragging?.id===e.pointerId)dragging=null;
});
miniHandle.addEventListener('keydown',e=>{
 if(desktopShell)return;
 const steps={ArrowLeft:[-1,0],ArrowRight:[1,0],ArrowUp:[0,-1],ArrowDown:[0,1]};
 if(e.key==='Home'){e.preventDefault();positionMini({x:innerWidth,y:0});return}
 const d=steps[e.key];if(!d||!miniPosition)return;
 e.preventDefault();const n=e.shiftKey?32:8;positionMini({x:miniPosition.x+d[0]*n,y:miniPosition.y+d[1]*n});
});
window.addEventListener('resize',()=>positionMini());
if(window.ResizeObserver)new ResizeObserver(()=>{if(!dragging)positionMini()}).observe(shell);
for(const b of document.querySelectorAll('[data-page],[data-go]'))b.onclick=()=>activate(b.dataset.page||b.dataset.go,true);
$('mini').onclick=$('miniNav').onclick=openMini;
$('expand').onclick=closeInline;
$('inlineMini').onclick=()=>{
 if(openingMini)return;
 if(floating){const win=floating.win;floating=null;win.close();$('mini').textContent='↘ Mini mode'}
 openInline();
};
let storedLayout='auto';
try{const v=localStorage.getItem('ntk-recorder-layout');if(layouts.includes(v))storedLayout=v}catch{}
const layoutButtons=[...document.querySelectorAll('[data-layout]')];
function showLayout(){
 const w=$('shell').clientWidth;
 const mode=w<=690?'Phone':w<=970?'Tablet':'Desktop';
 $('layoutInfo').textContent=(storedLayout==='auto'?'Auto':storedLayout[0].toUpperCase()+storedLayout.slice(1)+' selected')+' · '+mode+' layout at '+w+' px.';
}
function layout(v){
 storedLayout=v;$('shell').dataset.layout=v;
 for(const x of layoutButtons)x.setAttribute('aria-pressed',String(x.dataset.layout===v));
 try{localStorage.setItem('ntk-recorder-layout',v)}catch{}
 showLayout();
}
layoutButtons.forEach(b=>b.onclick=()=>layout(b.dataset.layout));
if(window.ResizeObserver)new ResizeObserver(showLayout).observe($('shell'));
layout(storedLayout);
for(let i=0;i<roles.length;i++){
 const label=document.createElement('label'), select=document.createElement('select');
 label.textContent=roles[i];select.id='channel'+i;
 select.add(new Option('Not assigned','-1'));
 for(let j=0;j<8;j++)select.add(new Option('Input '+(j+1),String(j)));
 select.value=String(i);label.append(select);$('routing').append(label);
 const row=document.createElement('div');row.className='fader';
 const title=document.createElement('b');title.textContent=roles[i];
 const slider=document.createElement('input');slider.type='range';slider.min=-60;slider.max=6;slider.value=mix[i];slider.setAttribute('aria-label',roles[i]+' level');
 const out=document.createElement('output');out.id='mixOut'+i;
 const m=document.createElement('button');m.type='button';m.className='ghost';m.textContent='Mute';m.id='mute'+i;m.setAttribute('aria-label','Mute '+roles[i]);
 slider.id='fader'+i;row.append(title,slider,out,m);$('faders').append(row);
 slider.oninput=()=>{mix[i]=Number(slider.value);muted[i]=false;selectedMix='Custom';updateMix();};
 m.onclick=()=>{muted[i]=!muted[i];selectedMix='Custom';updateMix()};
}
for(const k of Object.keys(musicPresets)){
 const b=document.createElement('button');b.type='button';b.className='ghost';b.textContent=k;b.dataset.mix=k;
 b.onclick=()=>chooseMix(k);$('presets').append(b);
}
function chooseMix(k){selectedMix=k;mix=musicPresets[k].slice();muted.fill(false);updateMix()}
function updateMix(){
 for(let i=0;i<5;i++){
  $('fader'+i).value=mix[i];$('mixOut'+i).value=muted[i]||mix[i]<=-60?'Muted':(mix[i]>0?'+':'')+mix[i]+' dB';
  $('mute'+i).setAttribute('aria-pressed',String(muted[i]||mix[i]<=-60));
 }
 document.querySelectorAll('[data-mix]').forEach(b=>b.setAttribute('aria-pressed',String(b.dataset.mix===selectedMix)));
 applyChannelGains();
}
function applyChannelGains(){
 if(!graph?.mixGains)return;
 const a=graph.channels?.[Number($('focus').value)],duck=(a&&selectedMix==='Voice Priority')?Math.min(1,Math.max(0,(a.lastPeak-.018)/.075)):0;
 graph.mixGains.forEach((g,i)=>{
  const base=(muted[i]||mix[i]<=-60)?0:Math.pow(10,mix[i]/20);
  const amount=i===Number($('focus').value)?0:i===3||i===4?.73:.48;
  g.gain.setTargetAtTime(base*(1-duck*amount),graph.ctx.currentTime,.065);
 });
}
function configureInputs(){
 const multi=$('inputMode').value==='multi';
 $('channelPanel').hidden=!multi;
 $('mixedInfo').hidden=multi||mixDemo;
 $('mixControls').hidden=!(multi||mixDemo);
 $('endMixDemo').hidden=!mixDemo;
 $('mixHeading').textContent=mixDemo?'Church presets · Sample channels':'Church presets';
 $('mixNotice').textContent=mixDemo?'Demo only: one voice sample and synthetic sounds. Nothing is recorded.':'Fader changes affect the saved mix. Separate original tracks are not saved yet.';
}
$('inputMode').onchange=configureInputs;
$('focus').onchange=applyChannelGains;
$('priority').onclick=()=>{chooseMix('Voice Priority');activate('mixer',true);};
$('tryMix').onclick=()=>audition(true,true);
$('endMixDemo').onclick=()=>audition(true,true);
$('visualDemo').onclick=()=>audition(true);
updateMix();configureInputs();
const taking=()=>['recording','paused','saving'].includes(state);
function setStatus(t,err=false){$('status').textContent=t;$('status').classList.toggle('bad',err);}
let selectedFormat='mp3', selectedQuality=128, availableFormats=Object.keys(formats);
function updateFormats(){
 const active=busy||taking();
 $('fileFormat').disabled=active; $('quality').disabled=active;
 $('qualityWrap').hidden=selectedFormat!=='mp3';
 $('formatBadge').textContent=selectedFormat==='mp3'?'MP3 · '+selectedQuality+' kbps':formats[selectedFormat]+' · 48 kHz';
 $('formatNote').textContent=!isLocal?'These are preview settings. Use the Windows launcher to record to a drive.':availableFormats.length>1?'Audio writes to a recovery WAV during recording. Compressed copies are created locally after you stop.':'WAV is available. Install FFmpeg to enable MP3 and other formats.';
 if(!taking())$('recordHint').textContent=isLocal?'Your take is saved to your computer.':'Preview only. Use the Windows launcher to make recordings.';
}
$('fileFormat').onchange=()=>{selectedFormat=$('fileFormat').value;updateFormats()};
$('quality').onchange=()=>{selectedQuality=Number($('quality').value);updateFormats()};
function update(){
 const use=taking(), active=!!graph;
 configureInputs();
 $('visualDemo').disabled=busy||use;
 $('visualDemo').textContent=showing('demo')?'Stop demo':'Play noise demo';
 $('tryMix').disabled=busy||use;
 $('inputMode').disabled=busy||use||showing('monitor')||!isLocal;
 for(let i=0;i<roles.length;i++)$('channel'+i).disabled=$('inputMode').disabled;
 updateFormats();
 $('badge').textContent=isLocal?'DIRECT TO DISK':'PRIVATE WEB PREVIEW';
 $('badge').parentElement.classList.toggle('demo',!isLocal);
 $('folder').textContent=isLocal?cfg.folder:'Windows launcher required for disk recording';
 $('record').disabled=busy||!isLocal||!!cfg?.active&&!use;
 $('record').classList.toggle('is-recording',use);$('record').querySelector('span').textContent=use?'Stop & save':'Record';
 $('pause').disabled=busy||!['recording','paused'].includes(state);$('pause').textContent=showing('paused')?'Resume':'Pause';
 $('listen').disabled=busy||!isLocal||use;$('listen').textContent=showing('monitor')?'Stop mic test':'Test microphone';
 $('demo').disabled=busy||use;$('demo').textContent=showing('demo')?'Stop demo':'Play noise demo';
 $('demoDisk').hidden=!isLocal;$('demoDisk').disabled=busy||use||!!cfg?.active;
 $('recover').hidden=!(isLocal&&cfg?.active&&!use);$('recover').disabled=busy;
 ['title','mic','suppress'].forEach(id=>$(id).disabled=busy||use||showing('monitor')||(id!=='title'&&!isLocal));
 const s={idle:'STANDBY',monitor:'MIC TEST',recording:'RECORDING',paused:'PAUSED',saving:'FINALIZING',demo:'DEMO AUDIO'};
 $('shell').dataset.recording=state; $('miniState').textContent=s[state];
 $('scopeState').textContent=s[state];$('liveDot').className=showing('recording')?'rec':active?'active':'';
 $('timerLabel').textContent=showing('demo')?'DEMO PLAYBACK':'TIME RECORDED';
}
async function getStatus(){
 if(!loopback||new URLSearchParams(location.search).has('web-preview'))return;
 const r=await fetch('./api/status',{cache:'no-store'});if(!r.ok)throw Error('Unable to reach the local launcher.');
 const c=await r.json();if(c?.app!=='ntk-recorder'||!c.token)throw Error('Unable to verify the local launcher.');
 cfg=c;isLocal=true;
 const next=(c.formats??['wav']).filter(f=>formats[f]);
 if(next.join(',')!==availableFormats.join(',')){
  availableFormats=next;selectedFormat=availableFormats.includes('mp3')?'mp3':'wav';
  $('fileFormat').replaceChildren(...availableFormats.map(f=>new Option(formats[f],f)));
  $('fileFormat').value=selectedFormat;
 }
}
async function api(name,body,extra={}){
 const raw=body instanceof ArrayBuffer;
 const r=await fetch('./api/'+name,{method:'POST',cache:'no-store',headers:{'Content-Type':raw?'application/octet-stream':'application/json','X-Recorder-Token':cfg.token,...extra},body:raw?body:JSON.stringify(body),signal:AbortSignal.timeout(14000)});
 const data=await r.json();if(!r.ok)throw Error(data.error||'The disk recorder did not confirm the request.');return data;
}
function preset(){return document.querySelector('[name=preset]:checked').value;}
function filters(){
 const p=preset();if(!graph)return;
 const t=graph.ctx.currentTime;
 graph.input.frequency.setTargetAtTime(p==='raw'?10:p==='voice'?85:75,t,.03);
 graph.clean.gain.setTargetAtTime(p==='generator'?1:0,t,.035);
 graph.dry.gain.setTargetAtTime(p==='generator'?0:1,t,.035);
 for(let i=0;i<3;i++){
  const id=['low','mid','high'][i],v=Number($(id).value);$(id+'Out').value=(v>0?'+':'')+v+' dB';
  graph.eq[i].gain.setTargetAtTime(v,t,.035);
 }
}
function band(ctx,type,hz,q=1){const n=ctx.createBiquadFilter();n.type=type;n.frequency.value=hz;n.Q.value=q;return n;}
async function audioGraph(demo,capture,fullDemo=false){
 const Audio=window.AudioContext||window.webkitAudioContext;if(!Audio)throw Error('Use current Chrome or Edge.');
 const ctx=new Audio({sampleRate:48000});const g={ctx,stream:null,source:null,extras:[]};
 try {
  await ctx.resume();
  if(demo){
   const response=await fetch('./demo.wav');if(!response.ok)throw Error('Could not load the built-in voice sample.');
   g.source=ctx.createBufferSource();g.source.buffer=await ctx.decodeAudioData(await response.arrayBuffer());g.source.loop=fullDemo;
  } else {
   if(!navigator.mediaDevices?.getUserMedia)throw Error('Microphone access needs the local launcher in Chrome or Edge.');
   const multi=$('inputMode').value==='multi';
   const mapping=roles.map((_,i)=>Number($('channel'+i).value));
   const routed=mapping.filter(x=>x>=0);
   if(multi&&(!routed.length||new Set(routed).size!==routed.length))throw Error('Assign each sound to a different input channel.');
   const need=Math.max(2,1+Math.max(...routed));
   g.stream=await navigator.mediaDevices.getUserMedia({audio:{channelCount:multi?{ideal:need}:1,echoCancellation:false,autoGainControl:false,noiseSuppression:!multi&&$('suppress').checked,...($('mic').value?{deviceId:{exact:$('mic').value}}:{})},video:false});
   g.source=ctx.createMediaStreamSource(g.stream);
   const actual=g.stream.getAudioTracks()[0]?.getSettings().channelCount;
   if(multi&&(!actual||actual<need)){
    $('inputState').textContent='Separate channels unavailable: '+(actual?'the browser reports '+actual:'the browser did not report a channel count')+'. Check your routing or switch to One mixed feed.';
    throw Error($('inputState').textContent);
   }
   $('inputState').textContent=multi?actual+' input channels detected. Listen and verify each assignment with the sound desk.':'One mixed feed selected.';
   if(multi){g.split=ctx.createChannelSplitter(actual);g.source.connect(g.split);g.mapping=mapping;}
   if(!$('mic').value)await listMics();
  }
  g.input=band(ctx,'highpass',75,.707);
  g.dry=ctx.createGain();g.clean=ctx.createGain();g.bus=ctx.createGain();
  const p=preset();g.dry.gain.value=p==='generator'?0:1;g.clean.gain.value=p==='generator'?1:0;g.input.frequency.value=p==='raw'?10:p==='voice'?85:75;
  g.notches=[50,100,150,200].map(f=>band(ctx,'notch',f,13));
  g.eq=[band(ctx,'lowshelf',180),band(ctx,'peaking',1300,.85),band(ctx,'highshelf',4500)];
  g.analyser=ctx.createAnalyser();g.analyser.fftSize=2048;g.wave=new Float32Array(2048);g.freq=new Uint8Array(1024);
  g.out=ctx.createGain();g.out.gain.value=demo&&!capture?0.76:0;
  if(g.split||fullDemo){
    g.channels=[];g.mixGains=roles.map(()=>ctx.createGain());
    const pre=ctx.createGain();pre.gain.value=.64;pre.connect(g.input);
    const sources=fullDemo?[g.source,...[226,349,69,521].map((f,i)=>{
      const o=ctx.createOscillator(),gain=ctx.createGain(),pulse=ctx.createOscillator(),depth=ctx.createGain();
      o.type=i===2?'triangle':'sine';o.frequency.value=f;gain.gain.value=.039; pulse.frequency.value=[2.1,3.2,4,1.8][i];depth.gain.value=.036;
      pulse.connect(depth).connect(gain.gain);o.connect(gain);g.extras.push(o,pulse);return gain;
    })]:null;
    roles.forEach((_,i)=>{
      const a=ctx.createAnalyser();a.fftSize=256;
      g.channels[i]={analyser:a,data:new Float32Array(256),lastPeak:0};
      if(fullDemo)sources[i].connect(a);
      else if(g.mapping[i]>=0)g.split.connect(a,g.mapping[i],0);
      a.connect(g.mixGains[i]).connect(pre);
    });
  }else g.source.connect(g.input);
  g.input.connect(g.dry).connect(g.bus);g.input.connect(g.notches[0]);
  g.notches.reduce((a,n,i)=>i?a.connect(n):n,g.notches[0]).connect(g.clean).connect(g.bus);
  g.eq.reduce((a,n)=>a.connect(n),g.bus).connect(g.analyser);
  g.analyser.connect(g.out).connect(ctx.destination);
  if(capture){
   if(!ctx.audioWorklet)throw Error('This browser cannot stream microphone audio to disk. Try current Chrome or Edge.');
   await ctx.audioWorklet.addModule('./pcm.js?ntk-recorder=1');
   g.worklet=new AudioWorkletNode(ctx,'disk-pcm',{channelCount:1,channelCountMode:'explicit',numberOfInputs:1,numberOfOutputs:1,outputChannelCount:[1]});
   const silent=ctx.createGain();silent.gain.value=0;g.analyser.connect(g.worklet).connect(silent).connect(ctx.destination);
   g.worklet.port.onmessage=handlePcm;
  }
  if(demo){
   if(!fullDemo)for(const [f,v] of [[50,.21],[100,.095],[150,.05],[200,.03]]){
    const o=ctx.createOscillator(),amp=ctx.createGain();o.frequency.value=f;amp.gain.value=v;
    o.connect(amp).connect(g.input);g.extras.push(o);
   }
   g.startDemo=()=>{const t=ctx.currentTime+.07;for(const o of g.extras){o.start(t);if(!fullDemo)o.stop(t+g.source.buffer.duration);}g.source.start(t);};
  }
  return g;
 } catch(e){g.stream?.getTracks().forEach(t=>t.stop());await ctx.close();throw e;}
}
async function listMics(){
 try{const all=(await navigator.mediaDevices.enumerateDevices()).filter(d=>d.kind==='audioinput'&&d.deviceId&&d.deviceId!=='default');
 const sel=$('mic'), old=sel.value;sel.replaceChildren(new Option('System default',''),...all.map((x,i)=>new Option(x.label||'Microphone '+(i+1),x.deviceId)));if(all.some(d=>d.deviceId===old))sel.value=old;
 }catch{}
}
async function killGraph(){
 const g=graph;graph=null;mixDemo=false;
 if(g){g.source.onended=null;g.stream?.getTracks().forEach(t=>t.stop());if(g.ctx.state!=='closed')await g.ctx.close();}
}
function handlePcm({data}){
 if(data.type==='drained'){finishAck?.(data.command);return;}
 if(!take||problem||data.type!=='pcm'||!data.bytes.byteLength)return;
 if(blocks>=16){problem=Error('Disk could not keep up. The written portion has been kept.');setTimeout(()=>stopTake(),0);return;}
 const id=take.id, index=seq++;blocks++;
 queue=queue.then(async()=>{
  if(problem)return;
  const r=await api('chunk',data.bytes,{'X-Recorder-Id':id,'X-Recorder-Sequence':String(index)});
  confirmed=r.seconds;const written=format(confirmed)+' confirmed on disk · '+Math.round(r.bytes/1024)+' KB PCM';$('written').textContent=written;$('recordHint').textContent=written;
 }).catch(e=>{problem=e;setTimeout(()=>stopTake(),0);}).finally(()=>{blocks--;});
}
function drain(cmd){
 return new Promise((resolve,reject)=>{
  const timer=setTimeout(()=>{finishAck=null;reject(Error('Audio capture stopped responding. The written portion was kept.'));},1800);
  finishAck=value=>{if(value===cmd){clearTimeout(timer);finishAck=null;resolve();}};
  graph.worklet.port.postMessage(cmd);
 });
}
function format(n){const dec=Math.floor(Math.max(0,n)*10),s=Math.floor(dec/10);return String(Math.floor(s/60)).padStart(2,'0')+':'+String(s%60).padStart(2,'0')+'.'+dec%10;}
async function begin(demo=false){
 if(busy||taking()||cfg?.active)return;
 busy=true;update();
 try{
  await killGraph();
  graph=await audioGraph(demo,true);
  graph.out.gain.value=0;
  if(demo)graph.source.onended=()=>stopTake();
  else for(const tr of graph.stream.getTracks()) tr.onended=()=>{if(taking()){problem=Error('Microphone disconnected. The written portion was kept.');stopTake();}};
  take=await api('start',{title:demo?'Noise-demo':$('title').value,rate:graph.ctx.sampleRate,format:selectedFormat,bitrate:selectedQuality});
  cfg.active=take.file;problem=null;seq=0;confirmed=0;elapsed=0;last=performance.now();blocks=0;queue=Promise.resolve();state='recording';ending=false;
  $('last').hidden=true;$('written').textContent='Writing: '+take.file;
  filters();applyChannelGains();graph.worklet.port.postMessage('record');if(demo)graph.startDemo();
  setStatus(demo?'Recording the built-in sample and test hum to a WAV on disk.':'Recording to '+take.file+'. Keep this tab and launcher open.');
 }catch(e){await killGraph();state='idle';setStatus(e.message||'Unable to start the recorder.',true);try{await getStatus();}catch{}}
 finally{busy=false;update();}
}
async function stopTake(){
 if(!take||ending)return;ending=true;busy=true;state='saving';update();
 try{
  if(graph?.worklet){try{await drain('stop');}catch(e){problem??=e;}}await queue;
  const result=await api('finish',{id:take.id});elapsed=result.seconds;confirmed=result.seconds;cfg.active=null;
  $('timer').value=format(elapsed);
  $('last').hidden=false;$('last').textContent='Saved: '+result.file;
  $('written').textContent=format(result.seconds)+' on disk · '+Math.round(result.bytes/1024)+' KB PCM';
  setStatus(problem?'Saved the confirmed portion. '+problem.message:result.encoding?'WAV is safe on your drive. Preparing the selected format…':'Saved on your drive. Open the recording folder to play the WAV.',!!problem);
  if(result.encoding)pollExport(result.encoding,result.file);
  else if(result.export_error)setStatus(result.export_error,true);
 }catch(e){setStatus('Could not confirm that the take closed. Already-written WAV audio is in your recording folder. '+e.message,true);try{await getStatus();}catch{}}
 finally{take=null;await killGraph();state='idle';busy=false;ending=false;update();}
}
async function pollExport(id,wav){
 try{
  for(let i=0;i<300;i++){
   await new Promise(r=>setTimeout(r,1200));
   const r=await api('export-status',{id});
   if(r.state==='working')continue;
   if(r.file){$('last').textContent='Saved: '+r.file+' · WAV safety copy kept';if(!taking())setStatus('Saved '+r.file+' on your drive. The WAV safety copy is also available.');}
   else if(!taking())setStatus('Could not make the compressed copy. Your WAV was saved: '+wav,true);
   return;
  }
  if(!taking())setStatus('Your WAV has been saved. Check the output folder for the compressed copy.');
 }catch{if(!taking())setStatus('Could not confirm the compressed copy. Your WAV was saved: '+wav,true)}
}
async function pause(){
 if(busy||!take||ending)return;
 if(showing('paused')){state='recording';elapsed=confirmed;last=performance.now();graph.worklet.port.postMessage('record');setStatus('Recording resumed.');update();return;}
 busy=true;elapsed+=(performance.now()-last)/1000;state='paused';update();
 try{await drain('pause');await queue;if(!ending){elapsed=confirmed;setStatus('Paused. Written audio is already on disk.');}}
 catch(e){problem??=e;stopTake();}
 finally{if(!ending){busy=false;update();}}
}
async function audition(demo,fullDemo=false){
 if(busy||taking())return;
 const stopped=(demo&&showing('demo')&&mixDemo===fullDemo)||(!demo&&showing('monitor'));busy=true;update();
 try{
  await killGraph();state='idle';elapsed=0;$('timer').value='00:00.0';
  if(stopped){setStatus('Stopped listening. No audio was saved.');return;}
  graph=await audioGraph(demo,false,fullDemo);mixDemo=fullDemo;state=demo?'demo':'monitor';last=performance.now();filters();applyChannelGains();
  if(demo){graph.source.onended=async()=>{if(showing('demo')){await killGraph();state='idle';setStatus('Demo finished. Try another preset to compare. No file was written.');update();}};graph.startDemo();}
  setStatus(fullDemo?'Playing separate sample channels. Adjust the mix to hear the difference.':demo?'Playing a built-in voice sample with deliberately added generator-like hum. Switch presets while it plays.':'Microphone is on. Watch the meter as you speak. Nothing is being recorded or played through your speakers.');
 }catch(e){await killGraph();state='idle';setStatus(e.message||'Could not start the audio input.',true);}
 finally{busy=false;update();}
}
$('record').onclick=()=>taking()?stopTake():begin();$('pause').onclick=pause;$('listen').onclick=()=>audition(false);$('demo').onclick=()=>audition(true);$('demoDisk').onclick=()=>begin(true);
$('recover').onclick=async()=>{
 if(taking()||busy)return;busy=true;update();
 try{const r=await api('recover',{});cfg.active=null;$('last').hidden=!r.file;$('last').textContent=r.file?'Recovered: '+r.file:'';setStatus('Closed the interrupted take. The WAV remains on your drive.');}
 catch(e){setStatus(e.message,true);}finally{busy=false;update();}
};
document.querySelectorAll('[name=preset]').forEach(el=>el.onchange=filters);
['low','mid','high'].forEach(id=>$(id).oninput=()=>{const v=Number($(id).value);$(id+'Out').value=(v>0?'+':'')+v+' dB';filters();});
$('reset').onclick=()=>{for(const id of ['low','mid','high']){$(id).value='0';$(id+'Out').value='0 dB';}filters();};
const views={meters:['INPUT LEVEL','Quiet','Peak hold','Clipping','Watch the level bounce and use the peak marker to catch loud sounds.'],radial:['FREQUENCY','Bass','Frequency around the circle','Treble','See the frequencies in a circular display. Use the level meters for precise peaks.'],wave:['AMPLITUDE','−1.0','0.0','+1.0','See the audio waveform. Useful for spotting silence or a sudden hit.'],spectrum:['FREQUENCY','60 Hz','1 kHz','14 kHz','See where the energy is, from bass to treble.'],waterfall:['TIME × FREQUENCY','Recent','Brighter = louder','Now','See frequencies over time. A steady line can help you spot hum.']};
const viewButtons=[...document.querySelectorAll('[data-view]')];
viewButtons.forEach(btn=>btn.onclick=()=>{view=btn.dataset.view;viewButtons.forEach(x=>x.setAttribute('aria-pressed',String(x.dataset.view===view)));$('scopeUnits').textContent=views[view][0];[...$('axis').children].forEach((x,i)=>x.textContent=views[view][i+1]);paint.clearRect(0,0,canvas.width,canvas.height);$('visualTitle').textContent=btn.textContent.trim().replace(/^[^A-Za-z]+/,'');$('visualHelp').textContent=views[view][4];});
function drawMeter(w,h,l,p){
 const x=w*.06,sw=w*.88,y=h*.35,sh=h*.28,n=48;
 for(let i=0;i<n;i++){
  paint.fillStyle=i/n<.72?'#86dabb':i/n<.9?'#f0ca83':'#f69382';
  paint.globalAlpha=i/n<l/100?.95:.19;
  paint.fillRect(x+i*sw/n,y,Math.max(1,sw/n-2),sh);
 }
 paint.globalAlpha=1;
 if(p>0){paint.fillStyle='#fff1db';paint.fillRect(x+sw*p/100,y-5,2,sh+10)}
}
function refreshInputLevel(){
 if(!graph)return 0;
 if(graph.channels){
  for(const c of graph.channels){
   c.analyser.getFloatTimeDomainData(c.data);c.lastPeak=0;
   for(const v of c.data)c.lastPeak=Math.max(c.lastPeak,Math.abs(v));
  }
  applyChannelGains();
 }
 const {analyser,wave}=graph;analyser.getFloatTimeDomainData(wave);
 let peak=0;for(const v of wave)peak=Math.max(peak,Math.abs(v));
 const db=peak?20*Math.log10(peak):-Infinity,level=Math.max(0,Math.min(100,(db+55)*100/55));
 $('level').style.width=level+'%';$('db').value=db<-60?'−∞ dB':db.toFixed(0)+' dB';
 return level;
}
function render(t){
 const width=Math.max(1,canvas.clientWidth),height=Math.max(1,canvas.clientHeight);
 if(canvas.width!==width||canvas.height!==height){canvas.width=width;canvas.height=height;}
 if(showing('recording'))$('timer').value=format(elapsed+(t-last)/1000);
 else if(showing('demo'))$('timer').value=format((t-last)/1000);
 else if(showing('paused'))$('timer').value=format(elapsed);
 if(view!=='waterfall'||!graph){paint.fillStyle='#10151a';paint.fillRect(0,0,width,height);paint.strokeStyle='#273238';paint.lineWidth=1;paint.beginPath();for(let i=1;i<12;i++){paint.moveTo(i*width/12,0);paint.lineTo(i*width/12,height);}for(let i=1;i<6;i++){paint.moveTo(0,i*height/6);paint.lineTo(width,i*height/6);}paint.stroke();}
 if(graph){
  const {analyser,wave,freq,ctx}=graph;
  const level=refreshInputLevel();
  if(view==='meters'){
   const dt=Math.min(100,t-prevFrame||16);levelSmooth=Math.max(level,levelSmooth-dt*.075);
   if(level>=peakHold){peakHold=level;peakAt=t}else if(t-peakAt>800)peakHold=Math.max(level,peakHold-dt*.028);
   drawMeter(width,height,levelSmooth,peakHold);prevFrame=t;
  }else if(view==='wave'){
   paint.beginPath();paint.lineWidth=1.5;paint.strokeStyle='#a9ead8';const n=wave.length;
   for(let i=0;i<width;i++){const y=(1-wave[Math.min(n-1,Math.floor(i*n/width))])*height/2;i?paint.lineTo(i,y):paint.moveTo(i,y);}paint.stroke();
  } else {
   analyser.getByteFrequencyData(freq);const bin=f=>Math.max(0,Math.min(freq.length-1,Math.round(f*analyser.fftSize/ctx.sampleRate)));
   if(view==='spectrum'){for(let i=0;i<66;i++){const f=60*Math.pow(14000/60,i/65),v=freq[bin(f)]/255,h=v*height;paint.fillStyle=i>55?'#dfad87':'#83cdbb';paint.fillRect(i*width/66,height-h,Math.max(1,width/66-2),h);}}
   else if(view==='radial'){
    const x=width/2,y=height/2,r=Math.min(width,height)*.24;
    paint.strokeStyle='#42766c';paint.beginPath();paint.arc(x,y,r*.9,0,2*Math.PI);paint.stroke();
    for(let i=0;i<76;i++){const a=i*Math.PI/38;const v=freq[bin(60*Math.pow(14000/60,i/75))]/255;const rr=r*(1+v*.9);paint.strokeStyle=i>60?'#dfad87':'#a9ead8';paint.lineWidth=2;paint.beginPath();paint.moveTo(x+r*Math.cos(a),y+r*Math.sin(a));paint.lineTo(x+rr*Math.cos(a),y+rr*Math.sin(a));paint.stroke();}
   }else if(t-lastBand>45){lastBand=t;paint.drawImage(canvas,-3,0);for(let y=0;y<height;y++){const f=45*Math.pow(14000/45,1-y/height),v=freq[bin(f)]/255;paint.fillStyle='hsl('+(195-175*v)+' 68% '+(9+51*v)+'%)';paint.fillRect(width-3,y,3,1);}}
  }
 } else {$('level').style.width='0%';$('db').value='−∞ dB';if(view==='meters')drawMeter(width,height,0,0);else{paint.strokeStyle='#79ad9b';paint.beginPath();paint.moveTo(0,height/2);paint.lineTo(width,height/2);paint.stroke();}}
 refreshFloating(t);
 requestAnimationFrame(render);
}
window.addEventListener('beforeunload',e=>{if(taking()){e.preventDefault();e.returnValue='';}});
try{await getStatus();}catch{}
update();requestAnimationFrame(render);
if(isLocal){listMics();setStatus(cfg.active?'An interrupted take is still open. Close it to preserve its confirmed WAV and start again.':'Ready. Test your microphone or record a sample directly to disk.');}
else setStatus('This is the private interface preview. Play the noise demo to try the filters and visualizations. Use the included Windows launcher for microphone recording and direct-to-disk files.');

// Only the native shell invokes this before closing the original WebView.
if(desktopShell)window.__ntkCloseRecorder=async()=>{
 try{
  if(take&&!ending)await stopTake();
  while(ending)await new Promise(r=>setTimeout(r,70));
  await killGraph();
 }finally{nativeAction('close')}
};
