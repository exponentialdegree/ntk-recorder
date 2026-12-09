class DiskPcm extends AudioWorkletProcessor {
  constructor() {
    super();
    this.buf=new Int16Array(Math.round(sampleRate/4));this.n=0;this.running=false;
    this.port.onmessage=({data})=>{
      if(data==='record') this.running=true;
      if(data==='pause'||data==='stop'){this.running=false;this.flush();this.port.postMessage({type:'drained',command:data});}
    };
  }
  flush(){
    if(!this.n)return;
    const output=new ArrayBuffer(this.n*2),view=new DataView(output);
    for(let i=0;i<this.n;i++)view.setInt16(i*2,this.buf[i],true);
    this.port.postMessage({type:'pcm',bytes:output},[output]);this.n=0;
  }
  process(inputs){
    const a=inputs[0]?.[0];
    if(this.running&&a)for(let i=0;i<a.length;i++){
      const s=Math.max(-1,Math.min(1,a[i]));this.buf[this.n++]=Math.round(s*(s<0?32768:32767));
      if(this.n===this.buf.length)this.flush();
    }
    return true;
  }
}
registerProcessor('disk-pcm',DiskPcm);
