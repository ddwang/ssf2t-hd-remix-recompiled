"""Exercise the extracted release in a new player folder on a hosted Windows VM."""
import ctypes
from ctypes import wintypes
import hashlib
import io
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time
from urllib.request import urlopen, Request
import zipfile

from PIL import ImageGrab

base = Path(os.environ['RUNNER_TEMP'])
source = Path(os.environ['GITHUB_WORKSPACE'])
private = os.environ.pop('WINDOWS_PREVIEW_QA_URL')
release_zip, = (base/'candidate').glob('*.zip')
checksum, = (base/'candidate').glob('*.sha256')
assert hashlib.sha256(release_zip.read_bytes()).hexdigest() == checksum.read_text().split()[0]
root = base/'release-smoke'
with zipfile.ZipFile(release_zip) as z:
    z.extractall(root)
game_exe, = root.glob('*/ssf2t_hd_remix.exe')
user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
test_key="start"
def snapshot(proc, name, tick):
    global test_key
    handles = []
    def record(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == proc.pid and user32.IsWindowVisible(hwnd):
            rect = wintypes.RECT()
            if user32.GetWindowRect(hwnd,ctypes.byref(rect)) and rect.right-rect.left>=300 and rect.bottom-rect.top>=200:
                handles.append((hwnd,(rect.left,rect.top,rect.right,rect.bottom)))
        return True
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL,wintypes.HWND,wintypes.LPARAM)(record)
    user32.EnumWindows(callback,0)
    if not handles:
        print(f'{name}: no visible process-owned windows',flush=True)
        return False
    hwnd,bbox=max(handles,key=lambda h:(h[1][2]-h[1][0])*(h[1][3]-h[1][1]))
    user32.SetForegroundWindow(hwnd)
    focused=user32.GetForegroundWindow()==hwnd
    print(f'{name}: handle={hwnd} bounds={bbox} foreground={focused}',flush=True)
    im=ImageGrab.grab(window=hwnd).convert('RGB')
    im.thumbnail((900,520))
    if max(hi-lo for lo,hi in im.getextrema())<10 and focused:
        im=ImageGrab.grab(bbox=bbox).convert('RGB')
        im.thumbnail((900,520))
    if max(hi-lo for lo,hi in im.getextrema())<10:
        print(f'{name}: solid window image',flush=True)
        return False
    payload=io.BytesIO()
    im.save(payload,format='PNG')
    with urlopen(Request(f'{private}/{name}-{tick:02}.png',data=payload.getvalue(),method='POST'),timeout=20) as r:
        assert r.status==204
        test_key=r.headers.get("X-Test-Key","space")
    return True

def tap(key):
    user32.keybd_event(key,0,0,0)
    time.sleep(.65)
    user32.keybd_event(key,0,2,0)

def exercise(name, args, ticks):
    with tempfile.TemporaryFile() as output:
        p=subprocess.Popen([str(game_exe),'--d3d12_adapter=-2',*args],cwd=game_exe.parent,stdout=output,stderr=output)
        seen=False
        try:
            for tick in range(ticks):
                time.sleep(4)
                if p.poll() is not None: raise RuntimeError(f'{name} exited with {p.returncode}')
                if True:
                    captured=snapshot(p,name,tick%100)
                    print(f'{name} sample {tick}: rendered window={captured}',flush=True)
                    seen |= captured
                if name=='game' and seen:
                    if test_key=='finish': break
                    if test_key=='start': tap(0x0d)
                    if test_key=='space': tap(0x20)
                    if test_key=='down': tap(0x28)
                    if test_key=='attack':
                        for key in (0x4C,0x20,0x4B): tap(key)
            if not seen: raise RuntimeError(f'{name} did not render a visible window')
        finally:
            if p.poll() is None:
                p.terminate()
                p.wait(15)
            for log in (game_exe.parent/'logs').glob('*.log'):
                for line in log.read_text(errors='replace').splitlines():
                    if re.search(r'DXGI adapter|\[error\]|\[critical\]|Direct3D|swap chain|FATAL|guest image|window',line,re.I):
                        print(line[:300])

subprocess.run(['whoami'])
subprocess.run(['query', 'session'], check=False)
exercise('launcher',[],4)
package_zip = base/'game-input.zip'
with urlopen(private+'/game.zip',timeout=120) as response, package_zip.open('wb') as dest:
    import shutil
    shutil.copyfileobj(response,dest)
with zipfile.ZipFile(package_zip) as z:
    stfs, = [i for i in z.infolist() if not i.is_dir()]
    package = base/'game-package'
    with z.open(stfs) as src,package.open('wb') as dst: shutil.copyfileobj(src,dst)
subprocess.run(['pwsh','-NoProfile','-File',str(source/'tools/extract_stfs.ps1'),'-Package',str(package),'-OutDir',str(game_exe.parent/'game')],check=True)
exercise('game',['--ssf2t_skip_launcher=true','--ssf2t_internal_render_scale=50','--window_width=640','--window_height=360'],180)
