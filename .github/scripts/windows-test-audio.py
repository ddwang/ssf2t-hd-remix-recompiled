from pathlib import Path
import subprocess
import time
from pywinauto import Desktop
from pywinauto.application import Application
app=Application(backend='win32').start(str(Path('VBCABLE_Setup_x64.exe').resolve()))
dialog=app.top_window()
dialog.wait('visible',timeout=20)
buttons=dialog.descendants(class_name='Button')
print('Setup buttons:',[b.window_text() for b in buttons],flush=True)
install,=[b for b in buttons if 'install driver' in b.window_text().lower() and 'uninstall' not in b.window_text().lower()]
install.click()
for _ in range(30):
    time.sleep(2)
    check=subprocess.run(['powershell','-NoProfile','-Command',"(Get-PnpDevice -Class AudioEndpoint -PresentOnly).FriendlyName"],capture_output=True,text=True)
    if 'CABLE Input' in check.stdout:
        print('Virtual playback endpoint ready.')
        break
    for w in app.windows():
        if w.class_name()=='#32770':
            for b in w.descendants(class_name='Button'):
                if b.window_text() in ('OK','&OK'): b.click()
else:
    raise RuntimeError('The virtual playback device did not appear.')
