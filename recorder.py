"""NTK Recorder: a browser interface backed by an on-device, append-only WAV writer."""
from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor
from argparse import ArgumentParser, SUPPRESS as argparse_suppressed
from datetime import datetime
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit
import hmac,json,os,re,secrets,shutil,struct,subprocess,sys,threading,webbrowser

ROOT=Path(__file__).resolve().parent
ASSETS={"","index.html","style.css","app.js","pcm.js","demo.wav","favicon.svg"}
MAX_PCM=3_500_000_000
MAX_CHUNK=192_000
ENCODERS={'mp3':('libmp3lame','.mp3'),'aac':('aac','.m4a'),'ogg':('libvorbis','.ogg'),'flac':('flac','.flac')}
BITRATES={64,96,128,160,192,224,256,320}

def no_console():
    return {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}


def desktop_ffmpeg():
    # Do not search the working directory or import an unverified binary into the installer.
    if not getattr(sys, "frozen", False): return None
    local=Path(sys.executable).resolve().parent/'ffmpeg.exe'
    if local.is_file(): return str(local)
    for folder in os.environ.get('PATH','').split(os.pathsep):
        path=Path(folder)
        if path.is_absolute() and (path/'ffmpeg.exe').is_file(): return str(path/'ffmpeg.exe')
    return None


def formats_for(ffmpeg):
    if not ffmpeg: return ('wav',)
    try:
        res=subprocess.run([ffmpeg,'-hide_banner','-encoders'],capture_output=True,text=True,encoding='utf-8',errors='replace',timeout=8,check=True,**no_console())
        audio={parts[1] for line in res.stdout.splitlines() if len(parts:=line.split())>=2 and len(parts[0])==6 and parts[0].startswith('A') and parts[1]!='='}
        return ('wav',*(name for name,(codec,_) in ENCODERS.items() if codec in audio))
    except (OSError, subprocess.SubprocessError):
        return ('wav',)


def header(rate,size):
    return struct.pack('<4sI4s4sIHHIIHH4sI',b'RIFF',36+size,b'WAVE',b'fmt ',16,1,1,rate,rate*2,2,16,b'data',size)

class Recorder:
    def __init__(self,folder,desktop=False):
        self.folder=folder.resolve()
        self.folder.mkdir(parents=True,exist_ok=True)
        self.lock=threading.Lock()
        self.active=None
        self.token=secrets.token_urlsafe(24)
        self.ffmpeg=desktop_ffmpeg() if desktop else shutil.which('ffmpeg')
        self.formats=formats_for(self.ffmpeg)
        self.jobs=OrderedDict()
        self.encoder=ThreadPoolExecutor(max_workers=1,thread_name_prefix='audio-export')
        self.format='wav'
        self.stop_exports=threading.Event()
        self.bitrate=128

    def start(self,title,rate,fmt='wav',bitrate=128):
        if type(rate)!=int or rate not in (44100,48000):
            raise ValueError('Select a supported device sample rate (44.1 or 48 kHz).')
        if not isinstance(title,str) or len(title)>80:
            raise ValueError('Enter a recording name no longer than 80 characters.')
        if not isinstance(fmt,str) or fmt not in self.formats:
            raise ValueError('This file format is not available on this computer.')
        if type(bitrate)!=int or bitrate not in BITRATES:
            raise ValueError('Select a supported MP3 bitrate.')
        safe=re.sub(r'[^a-zA-Z0-9_-]+','-',title).strip('-_')[:64] or 'Recording'
        with self.lock:
            if self.active: raise ValueError('A take is already open. Close or recover it before starting another.')
            if shutil.disk_usage(self.folder).free<20_000_000:
                raise OSError('Less than 20 MB free in the recording folder.')
            sid=secrets.token_hex(12)
            path=self.folder/f'{safe}_{datetime.now():%Y%m%d-%H%M%S}_{sid[:8]}.wav'
            with path.open('xb') as f:
                f.write(header(rate,0));f.flush();os.fsync(f.fileno())
            self.active=(sid,path,rate,0,0)
            self.format,self.bitrate=fmt,bitrate
            return dict(id=sid,file=path.name,rate=rate)

    def append(self,sid,seq,data):
        if not data or len(data)>MAX_CHUNK or len(data)%2: raise ValueError('Invalid audio block.')
        with self.lock:
            if not self.active or sid!=self.active[0]: raise ValueError('This take is not active.')
            _,path,rate,size,next_seq=self.active
            if seq==next_seq-1:
                return dict(bytes=size,seconds=size/(rate*2),next=next_seq)
            if seq!=next_seq: raise ValueError('Audio blocks arrived out of order; take preserved.')
            total=size+len(data)
            if total>MAX_PCM: raise ValueError('Maximum size reached. Close this take and start another.')
            if shutil.disk_usage(self.folder).free<8_000_000: raise OSError('Disk is nearly full. The confirmed audio was kept.')
            with path.open('r+b') as f:
                f.seek(44+size)
                f.write(data); f.truncate(44+total)
                f.seek(0);f.write(header(rate,total));f.flush();os.fsync(f.fileno())
            self.active=(sid,path,rate,total,next_seq+1)
            return dict(bytes=total,seconds=total/(rate*2),next=next_seq+1)

    def finish(self,sid=None):
        with self.lock:
            if not self.active: return dict(file=None,bytes=0,seconds=0)
            key,path,rate,size,_=self.active
            if sid is not None and sid!=key: raise ValueError('This take is not active.')
            with path.open('r+b') as f:
                f.truncate(44+size);f.seek(0);f.write(header(rate,size));f.flush();os.fsync(f.fileno())
            self.active=None
            result=dict(file=path.name,bytes=size,seconds=size/(rate*2))
            if sid is not None and size and self.format!='wav':
                if sum(v['state']=='working' for v in self.jobs.values())>=4:
                    result['export_error']='Export queue is full. Your WAV is safe.'
                else:
                    while len(self.jobs)>=20:
                        oldest=next(k for k,v in self.jobs.items() if v['state']!='working')
                        self.jobs.pop(oldest)
                    self.jobs[key]={'state':'working'}
                    self.encoder.submit(self.encode,key,path,self.format,self.bitrate)
                    result['encoding']=key
            return result

    def encode(self,key,path,fmt,bitrate):
        codec,ext=ENCODERS[fmt]
        output=path.with_suffix(ext)
        temp=path.with_name(path.stem+'.encoding'+ext)
        args=[self.ffmpeg,'-nostdin','-hide_banner','-loglevel','error','-n','-i',str(path),'-vn','-c:a',codec]
        if fmt=='mp3': args+=['-b:a',f'{bitrate}k']
        if fmt=='aac': args+=['-b:a','128k']
        if fmt=='ogg': args+=['-q:a','5']
        try:
            with subprocess.Popen([*args,str(temp)],stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,**no_console()) as process:
                elapsed=0.0
                while process.poll() is None:
                    if self.stop_exports.wait(.2) or elapsed>=3600:
                        process.kill()
                        process.wait()
                        raise OSError('Export stopped; the original WAV was kept.')
                    elapsed+=.2
                if process.returncode: raise OSError('Export failed; the original WAV was kept.')
            if temp.stat().st_size<=0: raise OSError('Empty encoding result.')
            if output.exists(): raise FileExistsError()
            temp.rename(output)
            done={'state':'complete','file':output.name}
        except (OSError,subprocess.SubprocessError):
            done={'state':'failed'}
            try: temp.unlink(missing_ok=True)
            except OSError: pass
        with self.lock: self.jobs[key]=done

    def export_status(self,key):
        with self.lock:
            return self.jobs.get(key,{'state':'failed'})

    def state(self):
        with self.lock:
            current=self.active
            return dict(app='ntk-recorder',token=self.token,folder=str(self.folder),active=current[1].name if current else None,formats=self.formats)

class Handler(SimpleHTTPRequestHandler):
    def log_message(self,*args): pass
    def end_headers(self):
        self.send_header('Cache-Control','no-store')
        self.send_header('X-Content-Type-Options','nosniff')
        self.send_header('Permissions-Policy','microphone=(self), camera=(), geolocation=()')
        self.send_header('Referrer-Policy','no-referrer')
        self.send_header('Content-Security-Policy',"default-src 'self'; connect-src 'self'; media-src 'self' blob:; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'; object-src 'none'; base-uri 'none'")
        super().end_headers()
    def reply(self,code,payload):
        data=json.dumps(payload,ensure_ascii=False).encode()
        self.send_response(code);self.send_header('Content-Type','application/json')
        self.send_header('Content-Length',str(len(data)));self.end_headers()
        if self.command!='HEAD':
            try: self.wfile.write(data)
            except (BrokenPipeError,ConnectionResetError): pass
    def allowed(self,post=False):
        host=self.headers.get('Host','')
        ports={self.server.server_port,getattr(self.server,'preview_port',None)}
        local={f'{name}:{port}' for port in ports if port for name in ('127.0.0.1','localhost')}
        origin=self.headers.get('Origin')
        allowed_origins={'http://'+host}
        if getattr(self.server,'preview_port',None): allowed_origins.add(f'http://127.0.0.1:{self.server.preview_port}')
        valid=host in local and (not origin or origin in allowed_origins)
        if post:
            valid &= bool(origin) and hmac.compare_digest(self.headers.get('X-Recorder-Token','').encode(),self.server.rec.token.encode())
        if not valid: self.reply(403,dict(error='Only the local recorder window can access this service.'))
        return valid
    def route(self):
        path=urlsplit(self.path).path
        prefix=getattr(self.server,'desktop_prefix',None)
        if prefix and not path.startswith(prefix):
            self.reply(403,dict(error='Open the recorder from the Windows app.'))
            return None
        return '/'+path[len(prefix):] if prefix else path
    def do_GET(self):
        if not self.allowed(): return
        path=self.route()
        if path is None: return
        if path=='/api/status': return self.reply(200,self.server.rec.state())
        if path[1:] not in ASSETS: return self.reply(404,dict(error='Not found.'))
        self.path=path
        return super().do_HEAD() if self.command=='HEAD' else super().do_GET()
    do_HEAD=do_GET
    def do_POST(self):
        if not self.allowed(True): return
        path=self.route()
        if path is None: return
        paths={'/api/start','/api/chunk','/api/finish','/api/recover','/api/export-status'}
        if path not in paths: return self.reply(404,dict(error='Not found.'))
        try:
            n=int(self.headers.get('Content-Length','0'))
            if not 0<n<=(MAX_CHUNK if path=='/api/chunk' else 2048): return self.reply(413,dict(error='Invalid request size.'))
            self.connection.settimeout(10);raw=self.rfile.read(n)
            if len(raw)!=n: raise ValueError('Incomplete recording request.')
            rec=self.server.rec
            if path=='/api/chunk':
                if self.headers.get('Content-Type')!='application/octet-stream': raise ValueError('Expected an audio block.')
                result=rec.append(self.headers.get('X-Recorder-Id'),int(self.headers.get('X-Recorder-Sequence','-1')),raw)
            else:
                if self.headers.get('Content-Type')!='application/json': raise ValueError('Expected recording controls.')
                req=json.loads(raw)
                if not isinstance(req,dict): raise ValueError('Expected recording controls.')
                if path=='/api/start': result=rec.start(req.get('title'),req.get('rate'),req.get('format','wav'),req.get('bitrate',128))
                elif path=='/api/recover': result=rec.finish()
                else:
                    if not isinstance(req.get('id'),str): raise ValueError('Choose an active take first.')
                    result=rec.export_status(req['id']) if path=='/api/export-status' else rec.finish(req['id'])
            return self.reply(200,result)
        except ValueError as e: return self.reply(422,dict(error=str(e)))
        except OSError: return self.reply(507,dict(error='Disk write or connection interrupted. Confirmed audio is in your recording folder.'))

def main():
    p=ArgumentParser(description=__doc__)
    p.add_argument('--port',type=int,default=8794)
    p.add_argument("--host",choices=["127.0.0.1"],default="127.0.0.1",help=argparse_suppressed)
    p.add_argument("--preview-port",type=int,choices=[4173],help=argparse_suppressed)
    p.add_argument("--strictPort",action="store_true",help=argparse_suppressed)
    p.add_argument('--folder',type=Path,default=Path.home()/'Music'/'NTK Recordings')
    p.add_argument('--open',action='store_true')
    p.add_argument('--desktop',action='store_true',help=argparse_suppressed)
    a=p.parse_args()
    if a.desktop and (a.port!=0 or a.open or a.preview_port): p.error('Desktop requires a private ephemeral port.')
    with ThreadingHTTPServer(('127.0.0.1',a.port),partial(Handler,directory=str(ROOT/'dist'))) as s:
        s.rec=Recorder(a.folder,desktop=a.desktop)
        s.preview_port=a.preview_port
        s.desktop_prefix='/'+secrets.token_hex(24)+'/' if a.desktop else None
        url=f'http://127.0.0.1:{s.server_port}'+(s.desktop_prefix or '/')
        if a.desktop:
            print('NTK_RECORDER_READY '+url,flush=True)
            def stop_when_parent_closes():
                try: sys.stdin.buffer.read(1)
                finally: s.shutdown()
            threading.Thread(target=stop_when_parent_closes,daemon=True,name='desktop-parent-watch').start()
        else:
            print(f'NTK Recorder: {url}\nWriting WAV files to: {s.rec.folder}',flush=True)
            if a.open: webbrowser.open(url)
        try: s.serve_forever()
        except KeyboardInterrupt: pass
        finally:
            s.rec.stop_exports.set()
            try: s.rec.finish()
            finally: s.rec.encoder.shutdown(wait=True,cancel_futures=True)
if __name__=='__main__': main()
