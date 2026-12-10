from pathlib import Path
from tempfile import TemporaryDirectory
from functools import partial
from http.server import ThreadingHTTPServer
import http.client,json,threading,unittest,wave
from recorder import Recorder,Handler

class RecorderTests(unittest.TestCase):
    def setUp(self):
        self.d=TemporaryDirectory()
        self.p=Path(self.d.name)
        self.rec=Recorder(self.p)
        self.addCleanup(self.d.cleanup)
        self.addCleanup(self.rec.encoder.shutdown)

    def test_incremental_valid_wav_and_hold_after_interruption(self):
        take=self.rec.start("My take",48000)
        p=self.p/take['file']
        self.assertEqual(p.stat().st_size,44)
        first=b'\x31\x23'*12000
        second=b'\x78\x0a'*8000
        self.assertEqual(self.rec.append(take['id'],0,first)['bytes'],len(first))
        with wave.open(str(p),'rb') as wav:
            self.assertEqual(wav.getparams()[:4],(1,2,48000,12000))
            self.assertEqual(wav.readframes(12000),first)
        self.assertEqual(self.rec.append(take['id'],0,first)['bytes'],len(first))
        self.rec.append(take['id'],1,second)
        self.assertEqual(p.stat().st_size,44+len(first+second))
        self.assertEqual(self.rec.finish()['bytes'],len(first+second))
        with wave.open(str(p),'rb') as wav: self.assertEqual(wav.readframes(20000),first+second)

    def test_names_ordering_and_new_take(self):
        a=self.rec.start("../../boundary",44100)
        self.assertTrue((self.p/a['file']).is_file())
        with self.assertRaises(ValueError): self.rec.start("Another",44100)
        with self.assertRaises(ValueError): self.rec.append(a['id'],1,b'\x01\x00')
        with self.assertRaises(ValueError): self.rec.append(a['id'],0,b'\x01')
        with self.assertRaises(ValueError): self.rec.finish('another')
        self.rec.finish(a['id'])
        self.assertNotEqual(self.rec.start("boundary",44100)['file'],a['file'])

    def test_recovery_wav_and_real_encoder(self):
        import shutil,subprocess,time
        probe=shutil.which('ffprobe')
        if not probe or 'mp3' not in self.rec.formats: self.skipTest('MP3 encoder or ffprobe not installed')
        for kind,expected in [('mp3','mp3'),('aac','aac'),('ogg','vorbis'),('flac','flac')]:
            if kind not in self.rec.formats: continue
            for bitrate in ([64,96,128,256,320] if kind=='mp3' else [128]):
                with self.subTest(kind=kind,bitrate=bitrate):
                    take=self.rec.start('Encoded',48000,kind,bitrate)
                    fname=self.p/take['file']
                    audio=b'\x21\x18'*48000
                    self.rec.append(take['id'],0,audio)
                    with wave.open(str(fname),'rb') as f: self.assertEqual(f.readframes(48000),audio)
                    job=self.rec.finish(take['id'])['encoding']
                    for _ in range(80):
                        result=self.rec.export_status(job)
                        if result['state']!='working': break
                        time.sleep(.05)
                    self.assertEqual(result['state'],'complete')
                    data=json.loads(subprocess.check_output([probe,'-v','error','-show_streams','-of','json',str(self.p/result['file'])]))
                    self.assertEqual(data['streams'][0]['codec_name'],expected)
                    if kind=='mp3': self.assertEqual(int(data['streams'][0]['bit_rate']),bitrate*1000)
                    self.assertTrue(fname.is_file())

    def test_does_not_encode_unapproved_formats(self):
        for fmt in ('ape','../../custom','',{}):
            with self.assertRaises(ValueError): self.rec.start('bad',48000,fmt,128)
        with self.assertRaises(ValueError): self.rec.start('bad',48000,'wav',62)

    def test_loopback_entrypoint_and_scoped_request(self):
        with ThreadingHTTPServer(('127.0.0.1',0),partial(Handler,directory=str(Path(__file__).parent/'dist'))) as svr:
            svr.rec=self.rec
            loop=threading.Thread(target=svr.serve_forever,daemon=True);loop.start()
            addr=f'127.0.0.1:{svr.server_port}'
            c=http.client.HTTPConnection(addr,timeout=3)
            def request(method,path,body=None,h=None):
                c.request(method,path,body,h or {})
                resp=c.getresponse()
                return resp.status,resp.read()
            try:
                self.assertIn(b'Ready for the service.',request('GET','/')[1])
                self.assertEqual(request('GET','/recorder.py')[0],404)
                self.assertEqual(request('GET','/api/status',h={'Host':'other.example'})[0],403)
                code,data=request('GET','/api/status')
                self.assertEqual(code,200)
                token=json.loads(data)['token']
                h={'Content-Type':'application/json','Origin':'http://'+addr,'X-Recorder-Token':token}
                params=json.dumps({'title':'Demo','rate':48000})
                self.assertEqual(request('POST','/api/start',params,{**h,'Origin':'https://example.invalid'})[0],403)
                code,result=request('POST','/api/start',params,h);self.assertEqual(code,200)
                take=json.loads(result)
                chunk={**h,'Content-Type':'application/octet-stream','X-Recorder-Sequence':'0','X-Recorder-Id':take['id']}
                self.assertEqual(request('POST','/api/chunk',b'\x00\x50'*480,chunk)[0],200)
                self.assertEqual((self.p/take['file']).stat().st_size,1004)
                self.assertEqual(request('POST','/api/finish',json.dumps({'id':take['id']}),h)[0],200)
            finally:
                c.close();svr.shutdown();loop.join()
    def test_desktop_engine_lifeline_and_private_endpoint(self):
        import subprocess,sys
        from urllib.parse import urlsplit

        process=subprocess.Popen(
            [sys.executable,str(Path(__file__).with_name('recorder.py')),'--desktop','--port','0','--folder',str(self.p)],
            stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True
        )
        try:
            banner=process.stdout.readline().strip()
            self.assertTrue(banner.startswith('NTK_RECORDER_READY '),banner)
            endpoint=urlsplit(banner.split(' ',1)[1])
            self.assertEqual(endpoint.hostname,'127.0.0.1')
            self.assertEqual(len(endpoint.path),50)
            connection=http.client.HTTPConnection(endpoint.netloc,timeout=3)
            def request(method,path,body=None,headers=None):
                connection.request(method,path,body,headers or {})
                response=connection.getresponse()
                return response.status,response.read()
            try:
                self.assertEqual(request('GET','/api/status')[0],403)
                self.assertEqual(request('GET',endpoint.path+'../recorder.py')[0],404)
                self.assertIn(b'Ready for the service.',request('GET',endpoint.path)[1])
                self.assertIn(b'desktopShell',request('GET',endpoint.path+'app.js')[1])
                status,raw=request('GET',endpoint.path+'api/status')
                self.assertEqual(status,200)
                token=json.loads(raw)['token']
                body=json.dumps(dict(title='Windows Installer Test',rate=48000))
                headers={'Content-Type':'application/json','Origin':'http://'+endpoint.netloc,'X-Recorder-Token':token}
                self.assertEqual(request('POST',endpoint.path+'api/start',body,{**headers,'Origin':'https://example.test'})[0],403)
                status,raw=request('POST',endpoint.path+'api/start',body,headers)
                self.assertEqual(status,200)
                take=json.loads(raw)
                chunk=b'\x11\x22'*4800
                headers.update({'Content-Type':'application/octet-stream','X-Recorder-Sequence':'0','X-Recorder-Id':take['id']})
                self.assertEqual(request('POST',endpoint.path+'api/chunk',chunk,headers)[0],200)
                process.stdin.close()
                self.assertEqual(process.wait(timeout=5),0)
                with wave.open(str(self.p/take['file']),'rb') as recorded:
                    self.assertEqual(recorded.readframes(4800),chunk)
            finally:
                connection.close()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
            for stream in (process.stdin,process.stdout,process.stderr):
                stream.close()

if __name__=='__main__':unittest.main()
